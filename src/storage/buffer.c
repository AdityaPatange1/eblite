/*
 * EBLite - Buffer Pool Implementation
 */

#include "buffer.h"
#include "../core/memory.h"
#include "../core/error.h"
#include "../core/hash.h"
#include <string.h>
#include <time.h>
#include <stdatomic.h>

/* Hash table size (power of 2) */
#define HASH_TABLE_SIZE 4096

/* Get current time in microseconds */
static uint64_t get_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* Buffer pool structure */
struct eb_buffer_pool {
    eb_page_file *pf;           /* Page file */

    /* Frames */
    eb_buffer_frame *frames;    /* Array of frames */
    size_t frame_count;         /* Number of frames */

    /* Hash table for page lookup */
    eb_buffer_frame **hash_table;
    size_t hash_size;

    /* LRU list (dummy head/tail) */
    eb_buffer_frame lru_head;
    eb_buffer_frame lru_tail;

    /* Free list */
    eb_buffer_frame *free_list;

    /* Statistics */
    atomic_uint_fast64_t hits;
    atomic_uint_fast64_t misses;
    atomic_uint_fast64_t evictions;
    atomic_uint_fast64_t flushes;
    atomic_uint_fast64_t pins;
    atomic_uint_fast64_t unpins;
    atomic_size_t dirty_count;
    atomic_size_t used_frames;

    /* Synchronization */
    pthread_mutex_t pool_lock;
    pthread_cond_t frame_available;

    /* Background flusher */
    bool flusher_enabled;
    pthread_t flusher_thread;
    bool flusher_running;
    int flush_interval_ms;
    double dirty_threshold;
};

/* ============================================================================
 * Internal Helpers
 * ============================================================================ */

static inline size_t hash_page_id(eb_page_id id) {
    return eb_hash_int(id) & (HASH_TABLE_SIZE - 1);
}

static void lru_remove(eb_buffer_frame *frame) {
    if (frame->lru_prev) {
        frame->lru_prev->lru_next = frame->lru_next;
    }
    if (frame->lru_next) {
        frame->lru_next->lru_prev = frame->lru_prev;
    }
    frame->lru_prev = NULL;
    frame->lru_next = NULL;
}

static void lru_insert_front(eb_buffer_pool *pool, eb_buffer_frame *frame) {
    frame->lru_next = pool->lru_head.lru_next;
    frame->lru_prev = &pool->lru_head;
    pool->lru_head.lru_next->lru_prev = frame;
    pool->lru_head.lru_next = frame;
}

static void hash_insert(eb_buffer_pool *pool, eb_buffer_frame *frame) {
    size_t idx = hash_page_id(frame->page_id);
    frame->hash_next = pool->hash_table[idx];
    pool->hash_table[idx] = frame;
}

static void hash_remove(eb_buffer_pool *pool, eb_buffer_frame *frame) {
    size_t idx = hash_page_id(frame->page_id);
    eb_buffer_frame **pp = &pool->hash_table[idx];
    while (*pp) {
        if (*pp == frame) {
            *pp = frame->hash_next;
            frame->hash_next = NULL;
            return;
        }
        pp = &(*pp)->hash_next;
    }
}

static eb_buffer_frame *hash_lookup(eb_buffer_pool *pool, eb_page_id page_id) {
    size_t idx = hash_page_id(page_id);
    eb_buffer_frame *frame = pool->hash_table[idx];
    while (frame) {
        if (frame->page_id == page_id && frame->in_use) {
            return frame;
        }
        frame = frame->hash_next;
    }
    return NULL;
}

static eb_buffer_frame *find_victim(eb_buffer_pool *pool) {
    /* LRU-K: find frame with oldest K-th access time */
    eb_buffer_frame *victim = NULL;
    uint64_t oldest_time = UINT64_MAX;

    /* Start from tail (least recently used) */
    eb_buffer_frame *frame = pool->lru_tail.lru_prev;

    while (frame != &pool->lru_head) {
        if (frame->pin_count == 0) {
            /* Use K=2: compare 2nd-to-last access time */
            uint64_t k_time = frame->access_time[0];
            if (k_time < oldest_time) {
                oldest_time = k_time;
                victim = frame;
            }
        }
        frame = frame->lru_prev;
    }

    return victim;
}

static int flush_frame(eb_buffer_pool *pool, eb_buffer_frame *frame) {
    if (frame->state != EB_FRAME_DIRTY) {
        return EB_OK;
    }

    int err = eb_page_file_write(pool->pf, frame->page_id, &frame->page);
    if (err != EB_OK) {
        return err;
    }

    frame->state = EB_FRAME_CLEAN;
    atomic_fetch_sub(&pool->dirty_count, 1);
    atomic_fetch_add(&pool->flushes, 1);

    return EB_OK;
}

static void *flusher_thread_func(void *arg) {
    eb_buffer_pool *pool = arg;

    while (pool->flusher_running) {
        /* Sleep for interval */
        struct timespec ts = {
            .tv_sec = pool->flush_interval_ms / 1000,
            .tv_nsec = (pool->flush_interval_ms % 1000) * 1000000
        };
        nanosleep(&ts, NULL);

        if (!pool->flusher_running) break;

        /* Check dirty ratio */
        size_t dirty = atomic_load(&pool->dirty_count);
        size_t used = atomic_load(&pool->used_frames);

        if (used > 0 && (double)dirty / used > pool->dirty_threshold) {
            /* Flush some dirty pages */
            pthread_mutex_lock(&pool->pool_lock);

            size_t to_flush = dirty / 2;  /* Flush half */
            if (to_flush < 8) to_flush = dirty;

            size_t flushed = 0;
            for (size_t i = 0; i < pool->frame_count && flushed < to_flush; i++) {
                eb_buffer_frame *frame = &pool->frames[i];
                if (frame->in_use && frame->state == EB_FRAME_DIRTY &&
                    frame->pin_count == 0) {
                    pthread_rwlock_wrlock(&frame->latch);
                    if (frame->pin_count == 0 && frame->state == EB_FRAME_DIRTY) {
                        flush_frame(pool, frame);
                        flushed++;
                    }
                    pthread_rwlock_unlock(&frame->latch);
                }
            }

            pthread_mutex_unlock(&pool->pool_lock);
        }
    }

    return NULL;
}

/* ============================================================================
 * Buffer Pool API Implementation
 * ============================================================================ */

eb_buffer_pool *eb_buffer_pool_create(eb_page_file *pf,
                                       const eb_buffer_config *config) {
    if (!pf) {
        EB_ERROR(EB_ERROR, "Invalid page file");
        return NULL;
    }

    eb_buffer_pool *pool = eb_calloc(1, sizeof(eb_buffer_pool));
    if (!pool) {
        EB_ERROR_OOM();
        return NULL;
    }

    pool->pf = pf;

    /* Calculate frame count */
    size_t pool_size = config ? config->pool_size : EB_BUFFER_DEFAULT_SIZE;
    size_t frame_count = config && config->frame_count > 0
                             ? config->frame_count
                             : pool_size / EB_PAGE_SIZE;
    if (frame_count < 16) frame_count = 16;

    pool->frame_count = frame_count;

    /* Allocate frames */
    pool->frames = eb_calloc(frame_count, sizeof(eb_buffer_frame));
    if (!pool->frames) {
        eb_free(pool);
        EB_ERROR_OOM();
        return NULL;
    }

    /* Initialize frames */
    for (size_t i = 0; i < frame_count; i++) {
        eb_buffer_frame *frame = &pool->frames[i];
        frame->page_id = EB_PAGE_INVALID;
        frame->state = EB_FRAME_EMPTY;
        pthread_rwlock_init(&frame->latch, NULL);

        /* Add to free list */
        frame->lru_next = pool->free_list;
        pool->free_list = frame;
    }

    /* Allocate hash table */
    pool->hash_size = HASH_TABLE_SIZE;
    pool->hash_table = eb_calloc(pool->hash_size, sizeof(eb_buffer_frame *));
    if (!pool->hash_table) {
        eb_free(pool->frames);
        eb_free(pool);
        EB_ERROR_OOM();
        return NULL;
    }

    /* Initialize LRU list */
    pool->lru_head.lru_next = &pool->lru_tail;
    pool->lru_tail.lru_prev = &pool->lru_head;

    /* Initialize synchronization */
    pthread_mutex_init(&pool->pool_lock, NULL);
    pthread_cond_init(&pool->frame_available, NULL);

    /* Configure flusher */
    pool->flusher_enabled = config ? config->enable_flusher
                                   : EB_BUFFER_DEFAULT_FLUSHER;
    pool->flush_interval_ms = config ? config->flush_interval_ms
                                     : EB_BUFFER_DEFAULT_INTERVAL;
    pool->dirty_threshold = config ? config->dirty_threshold
                                   : EB_BUFFER_DEFAULT_THRESHOLD;

    /* Start flusher thread */
    if (pool->flusher_enabled) {
        pool->flusher_running = true;
        pthread_create(&pool->flusher_thread, NULL, flusher_thread_func, pool);
    }

    return pool;
}

eb_buffer_pool *eb_buffer_pool_create_default(eb_page_file *pf) {
    return eb_buffer_pool_create(pf, NULL);
}

void eb_buffer_pool_destroy(eb_buffer_pool *pool) {
    if (!pool) return;

    /* Stop flusher */
    if (pool->flusher_enabled && pool->flusher_running) {
        pool->flusher_running = false;
        pthread_join(pool->flusher_thread, NULL);
    }

    /* Flush all dirty pages */
    eb_buffer_flush_all(pool);

    /* Cleanup frames */
    for (size_t i = 0; i < pool->frame_count; i++) {
        pthread_rwlock_destroy(&pool->frames[i].latch);
    }

    eb_free(pool->frames);
    eb_free(pool->hash_table);
    pthread_mutex_destroy(&pool->pool_lock);
    pthread_cond_destroy(&pool->frame_available);
    eb_free(pool);
}

eb_page *eb_buffer_fetch_page(eb_buffer_pool *pool, eb_page_id page_id,
                               bool exclusive) {
    if (!pool || page_id == EB_PAGE_INVALID) {
        EB_ERROR(EB_ERROR, "Invalid arguments");
        return NULL;
    }

    pthread_mutex_lock(&pool->pool_lock);

    /* Check if already in pool */
    eb_buffer_frame *frame = hash_lookup(pool, page_id);

    if (frame) {
        /* Hit! */
        atomic_fetch_add(&pool->hits, 1);

        /* Update LRU-K access times */
        frame->access_time[0] = frame->access_time[1];
        frame->access_time[1] = get_time_us();
        frame->access_count++;

        /* Move to front of LRU list */
        lru_remove(frame);
        lru_insert_front(pool, frame);

        /* Pin */
        frame->pin_count++;
        atomic_fetch_add(&pool->pins, 1);

        pthread_mutex_unlock(&pool->pool_lock);

        /* Acquire latch */
        if (exclusive) {
            pthread_rwlock_wrlock(&frame->latch);
        } else {
            pthread_rwlock_rdlock(&frame->latch);
        }

        return &frame->page;
    }

    /* Miss - need to load page */
    atomic_fetch_add(&pool->misses, 1);

    /* Get a frame (from free list or evict) */
    frame = pool->free_list;
    if (frame) {
        pool->free_list = frame->lru_next;
        frame->lru_next = NULL;
    } else {
        /* Need to evict */
        frame = find_victim(pool);
        if (!frame) {
            pthread_mutex_unlock(&pool->pool_lock);
            EB_ERROR(EB_BUSY, "No frames available");
            return NULL;
        }

        /* Remove from hash and LRU */
        hash_remove(pool, frame);
        lru_remove(frame);

        /* Flush if dirty */
        if (frame->state == EB_FRAME_DIRTY) {
            pthread_rwlock_wrlock(&frame->latch);
            flush_frame(pool, frame);
            pthread_rwlock_unlock(&frame->latch);
        }

        atomic_fetch_add(&pool->evictions, 1);
    }

    /* Initialize frame */
    frame->page_id = page_id;
    frame->state = EB_FRAME_EMPTY;
    frame->pin_count = 1;
    frame->access_time[0] = 0;
    frame->access_time[1] = get_time_us();
    frame->access_count = 1;
    frame->in_use = true;

    /* Add to hash and LRU */
    hash_insert(pool, frame);
    lru_insert_front(pool, frame);
    atomic_fetch_add(&pool->used_frames, 1);
    atomic_fetch_add(&pool->pins, 1);

    pthread_mutex_unlock(&pool->pool_lock);

    /* Load page from disk */
    pthread_rwlock_wrlock(&frame->latch);

    int err = eb_page_file_read(pool->pf, page_id, &frame->page);
    if (err != EB_OK) {
        /* Failed to load - mark frame as empty */
        pthread_rwlock_unlock(&frame->latch);

        pthread_mutex_lock(&pool->pool_lock);
        hash_remove(pool, frame);
        lru_remove(frame);
        frame->in_use = false;
        frame->page_id = EB_PAGE_INVALID;
        frame->pin_count = 0;
        frame->lru_next = pool->free_list;
        pool->free_list = frame;
        atomic_fetch_sub(&pool->used_frames, 1);
        atomic_fetch_sub(&pool->pins, 1);
        pthread_mutex_unlock(&pool->pool_lock);

        return NULL;
    }

    frame->state = EB_FRAME_CLEAN;

    if (!exclusive) {
        /* Downgrade to read lock */
        pthread_rwlock_unlock(&frame->latch);
        pthread_rwlock_rdlock(&frame->latch);
    }

    return &frame->page;
}

void eb_buffer_unpin_page(eb_buffer_pool *pool, eb_page_id page_id, bool dirty) {
    if (!pool || page_id == EB_PAGE_INVALID) return;

    pthread_mutex_lock(&pool->pool_lock);

    eb_buffer_frame *frame = hash_lookup(pool, page_id);
    if (!frame || frame->pin_count == 0) {
        pthread_mutex_unlock(&pool->pool_lock);
        return;
    }

    /* Mark dirty if needed */
    if (dirty && frame->state == EB_FRAME_CLEAN) {
        frame->state = EB_FRAME_DIRTY;
        atomic_fetch_add(&pool->dirty_count, 1);
    }

    frame->pin_count--;
    atomic_fetch_add(&pool->unpins, 1);

    /* Release latch */
    pthread_rwlock_unlock(&frame->latch);

    /* Signal waiters if frame became available */
    if (frame->pin_count == 0) {
        pthread_cond_signal(&pool->frame_available);
    }

    pthread_mutex_unlock(&pool->pool_lock);
}

eb_page *eb_buffer_new_page(eb_buffer_pool *pool, eb_page_id *page_id,
                             eb_page_type type) {
    if (!pool || !page_id) {
        EB_ERROR(EB_ERROR, "Invalid arguments");
        return NULL;
    }

    /* Allocate page ID from file */
    eb_page_id new_id = eb_page_file_alloc(pool->pf);
    if (new_id == EB_PAGE_INVALID) {
        return NULL;
    }

    /* Fetch the new page (this will create an empty frame) */
    pthread_mutex_lock(&pool->pool_lock);

    /* Get a frame */
    eb_buffer_frame *frame = pool->free_list;
    if (frame) {
        pool->free_list = frame->lru_next;
        frame->lru_next = NULL;
    } else {
        frame = find_victim(pool);
        if (!frame) {
            pthread_mutex_unlock(&pool->pool_lock);
            EB_ERROR(EB_BUSY, "No frames available");
            return NULL;
        }

        hash_remove(pool, frame);
        lru_remove(frame);

        if (frame->state == EB_FRAME_DIRTY) {
            pthread_rwlock_wrlock(&frame->latch);
            flush_frame(pool, frame);
            pthread_rwlock_unlock(&frame->latch);
        }

        atomic_fetch_add(&pool->evictions, 1);
    }

    /* Initialize frame with new page */
    frame->page_id = new_id;
    eb_page_init(&frame->page, new_id, type);
    frame->state = EB_FRAME_DIRTY;
    frame->pin_count = 1;
    frame->access_time[0] = 0;
    frame->access_time[1] = get_time_us();
    frame->access_count = 1;
    frame->in_use = true;

    hash_insert(pool, frame);
    lru_insert_front(pool, frame);
    atomic_fetch_add(&pool->used_frames, 1);
    atomic_fetch_add(&pool->dirty_count, 1);
    atomic_fetch_add(&pool->pins, 1);

    pthread_mutex_unlock(&pool->pool_lock);

    pthread_rwlock_wrlock(&frame->latch);

    *page_id = new_id;
    return &frame->page;
}

int eb_buffer_delete_page(eb_buffer_pool *pool, eb_page_id page_id) {
    if (!pool || page_id == EB_PAGE_INVALID) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    pthread_mutex_lock(&pool->pool_lock);

    eb_buffer_frame *frame = hash_lookup(pool, page_id);
    if (frame) {
        if (frame->pin_count > 0) {
            pthread_mutex_unlock(&pool->pool_lock);
            return EB_ERROR(EB_BUSY, "Page is pinned");
        }

        /* Remove from pool */
        hash_remove(pool, frame);
        lru_remove(frame);

        if (frame->state == EB_FRAME_DIRTY) {
            atomic_fetch_sub(&pool->dirty_count, 1);
        }

        frame->in_use = false;
        frame->page_id = EB_PAGE_INVALID;
        frame->state = EB_FRAME_EMPTY;
        frame->lru_next = pool->free_list;
        pool->free_list = frame;
        atomic_fetch_sub(&pool->used_frames, 1);
    }

    pthread_mutex_unlock(&pool->pool_lock);

    /* Free page in file */
    return eb_page_file_free(pool->pf, page_id);
}

void eb_buffer_read_lock(eb_buffer_pool *pool, eb_page_id page_id) {
    eb_buffer_frame *frame = eb_buffer_get_frame(pool, page_id);
    if (frame) {
        pthread_rwlock_rdlock(&frame->latch);
    }
}

void eb_buffer_read_unlock(eb_buffer_pool *pool, eb_page_id page_id) {
    eb_buffer_frame *frame = eb_buffer_get_frame(pool, page_id);
    if (frame) {
        pthread_rwlock_unlock(&frame->latch);
    }
}

void eb_buffer_write_lock(eb_buffer_pool *pool, eb_page_id page_id) {
    eb_buffer_frame *frame = eb_buffer_get_frame(pool, page_id);
    if (frame) {
        pthread_rwlock_wrlock(&frame->latch);
    }
}

void eb_buffer_write_unlock(eb_buffer_pool *pool, eb_page_id page_id) {
    eb_buffer_frame *frame = eb_buffer_get_frame(pool, page_id);
    if (frame) {
        pthread_rwlock_unlock(&frame->latch);
    }
}

int eb_buffer_flush_page(eb_buffer_pool *pool, eb_page_id page_id) {
    if (!pool || page_id == EB_PAGE_INVALID) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    pthread_mutex_lock(&pool->pool_lock);
    eb_buffer_frame *frame = hash_lookup(pool, page_id);
    pthread_mutex_unlock(&pool->pool_lock);

    if (!frame) {
        return EB_OK;  /* Not in pool, nothing to flush */
    }

    pthread_rwlock_wrlock(&frame->latch);
    int err = flush_frame(pool, frame);
    pthread_rwlock_unlock(&frame->latch);

    return err;
}

int eb_buffer_flush_all(eb_buffer_pool *pool) {
    if (!pool) return EB_ERROR(EB_ERROR, "Invalid pool");

    pthread_mutex_lock(&pool->pool_lock);

    for (size_t i = 0; i < pool->frame_count; i++) {
        eb_buffer_frame *frame = &pool->frames[i];
        if (frame->in_use && frame->state == EB_FRAME_DIRTY) {
            pthread_rwlock_wrlock(&frame->latch);
            flush_frame(pool, frame);
            pthread_rwlock_unlock(&frame->latch);
        }
    }

    pthread_mutex_unlock(&pool->pool_lock);

    return eb_page_file_sync(pool->pf);
}

int eb_buffer_checkpoint(eb_buffer_pool *pool, eb_lsn checkpoint_lsn) {
    if (!pool) return EB_ERROR(EB_ERROR, "Invalid pool");

    pthread_mutex_lock(&pool->pool_lock);

    for (size_t i = 0; i < pool->frame_count; i++) {
        eb_buffer_frame *frame = &pool->frames[i];
        if (frame->in_use && frame->state == EB_FRAME_DIRTY &&
            frame->page.header.lsn <= checkpoint_lsn) {
            pthread_rwlock_wrlock(&frame->latch);
            flush_frame(pool, frame);
            pthread_rwlock_unlock(&frame->latch);
        }
    }

    pthread_mutex_unlock(&pool->pool_lock);

    return eb_page_file_sync(pool->pf);
}

void eb_buffer_get_stats(eb_buffer_pool *pool, eb_buffer_stats *stats) {
    if (!pool || !stats) return;

    stats->hits = atomic_load(&pool->hits);
    stats->misses = atomic_load(&pool->misses);
    stats->evictions = atomic_load(&pool->evictions);
    stats->flushes = atomic_load(&pool->flushes);
    stats->pins = atomic_load(&pool->pins);
    stats->unpins = atomic_load(&pool->unpins);
    stats->dirty_count = atomic_load(&pool->dirty_count);
    stats->used_frames = atomic_load(&pool->used_frames);
    stats->total_frames = pool->frame_count;

    uint64_t total = stats->hits + stats->misses;
    stats->hit_ratio = total > 0 ? (double)stats->hits / total : 0.0;
}

void eb_buffer_reset_stats(eb_buffer_pool *pool) {
    if (!pool) return;

    atomic_store(&pool->hits, 0);
    atomic_store(&pool->misses, 0);
    atomic_store(&pool->evictions, 0);
    atomic_store(&pool->flushes, 0);
    atomic_store(&pool->pins, 0);
    atomic_store(&pool->unpins, 0);
}

void eb_buffer_set_flusher(eb_buffer_pool *pool, bool enable) {
    if (!pool) return;

    if (enable && !pool->flusher_enabled) {
        pool->flusher_enabled = true;
        pool->flusher_running = true;
        pthread_create(&pool->flusher_thread, NULL, flusher_thread_func, pool);
    } else if (!enable && pool->flusher_enabled) {
        pool->flusher_running = false;
        pthread_join(pool->flusher_thread, NULL);
        pool->flusher_enabled = false;
    }
}

eb_buffer_frame *eb_buffer_get_frame(eb_buffer_pool *pool, eb_page_id page_id) {
    if (!pool) return NULL;

    pthread_mutex_lock(&pool->pool_lock);
    eb_buffer_frame *frame = hash_lookup(pool, page_id);
    pthread_mutex_unlock(&pool->pool_lock);

    return frame;
}

bool eb_buffer_contains(eb_buffer_pool *pool, eb_page_id page_id) {
    return eb_buffer_get_frame(pool, page_id) != NULL;
}

void eb_buffer_prefetch(eb_buffer_pool *pool, eb_page_id start, int count) {
    if (!pool || count <= 0) return;

    /* Simple prefetch: just fetch and immediately unpin */
    for (int i = 0; i < count; i++) {
        eb_page_id id = start + i;
        eb_page *page = eb_buffer_fetch_page(pool, id, false);
        if (page) {
            eb_buffer_unpin_page(pool, id, false);
        }
    }
}
