/*
 * EBLite - Buffer Pool
 *
 * LRU-K buffer pool for caching pages in memory.
 * Features:
 * - LRU-K (K=2) replacement policy
 * - Pin/unpin semantics with reference counting
 * - Dirty page tracking
 * - Background flusher thread
 */

#ifndef EBLITE_STORAGE_BUFFER_H
#define EBLITE_STORAGE_BUFFER_H

#include "page.h"
#include <pthread.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_buffer_pool eb_buffer_pool;
typedef struct eb_buffer_frame eb_buffer_frame;

/* Buffer pool configuration */
typedef struct eb_buffer_config {
    size_t pool_size;           /* Total pool size in bytes */
    size_t frame_count;         /* Number of frames (or 0 for auto) */
    bool enable_flusher;        /* Enable background flusher */
    int flush_interval_ms;      /* Flusher interval */
    double dirty_threshold;     /* Flush when dirty ratio exceeds this */
} eb_buffer_config;

/* Default configuration */
#define EB_BUFFER_DEFAULT_SIZE      (64 * 1024 * 1024)  /* 64MB */
#define EB_BUFFER_DEFAULT_FLUSHER   true
#define EB_BUFFER_DEFAULT_INTERVAL  1000                /* 1 second */
#define EB_BUFFER_DEFAULT_THRESHOLD 0.5                 /* 50% dirty */

/* Buffer frame state */
typedef enum eb_frame_state {
    EB_FRAME_EMPTY = 0,     /* Frame is empty */
    EB_FRAME_CLEAN,         /* Frame contains clean page */
    EB_FRAME_DIRTY,         /* Frame contains dirty page */
} eb_frame_state;

/* Buffer frame (internal) */
struct eb_buffer_frame {
    eb_page page;           /* The actual page data */
    eb_page_id page_id;     /* Page ID (or INVALID if empty) */
    eb_frame_state state;   /* Frame state */
    int32_t pin_count;      /* Number of pins */
    uint64_t access_time[2]; /* LRU-K: last K access times */
    int access_count;       /* Total access count */
    bool in_use;            /* Frame is allocated */

    /* List pointers */
    eb_buffer_frame *lru_prev;
    eb_buffer_frame *lru_next;
    eb_buffer_frame *hash_next;

    /* Latch for concurrent access */
    pthread_rwlock_t latch;
};

/* Buffer pool statistics */
typedef struct eb_buffer_stats {
    uint64_t hits;              /* Cache hits */
    uint64_t misses;            /* Cache misses */
    uint64_t evictions;         /* Pages evicted */
    uint64_t flushes;           /* Pages flushed */
    uint64_t pins;              /* Pin operations */
    uint64_t unpins;            /* Unpin operations */
    size_t dirty_count;         /* Current dirty pages */
    size_t used_frames;         /* Frames in use */
    size_t total_frames;        /* Total frames */
    double hit_ratio;           /* Hit ratio */
} eb_buffer_stats;

/* ============================================================================
 * Buffer Pool API
 * ============================================================================ */

/* Create buffer pool */
eb_buffer_pool *eb_buffer_pool_create(eb_page_file *pf,
                                       const eb_buffer_config *config);

/* Create with default configuration */
eb_buffer_pool *eb_buffer_pool_create_default(eb_page_file *pf);

/* Destroy buffer pool (flushes all dirty pages) */
void eb_buffer_pool_destroy(eb_buffer_pool *pool);

/* ============================================================================
 * Page Access
 * ============================================================================ */

/* Fetch page with pin (blocks if page is being loaded) */
eb_page *eb_buffer_fetch_page(eb_buffer_pool *pool, eb_page_id page_id,
                               bool exclusive);

/* Unpin page (must be called after fetch) */
void eb_buffer_unpin_page(eb_buffer_pool *pool, eb_page_id page_id,
                          bool dirty);

/* Create new page (allocates and pins) */
eb_page *eb_buffer_new_page(eb_buffer_pool *pool, eb_page_id *page_id,
                             eb_page_type type);

/* Delete page (removes from pool and frees) */
int eb_buffer_delete_page(eb_buffer_pool *pool, eb_page_id page_id);

/* ============================================================================
 * Frame Locking
 * ============================================================================ */

/* Acquire read lock on frame (for concurrent read access) */
void eb_buffer_read_lock(eb_buffer_pool *pool, eb_page_id page_id);

/* Release read lock */
void eb_buffer_read_unlock(eb_buffer_pool *pool, eb_page_id page_id);

/* Acquire write lock on frame (for exclusive access) */
void eb_buffer_write_lock(eb_buffer_pool *pool, eb_page_id page_id);

/* Release write lock */
void eb_buffer_write_unlock(eb_buffer_pool *pool, eb_page_id page_id);

/* ============================================================================
 * Flushing
 * ============================================================================ */

/* Flush specific page to disk */
int eb_buffer_flush_page(eb_buffer_pool *pool, eb_page_id page_id);

/* Flush all dirty pages */
int eb_buffer_flush_all(eb_buffer_pool *pool);

/* Checkpoint (flush dirty pages with LSN <= checkpoint_lsn) */
int eb_buffer_checkpoint(eb_buffer_pool *pool, eb_lsn checkpoint_lsn);

/* ============================================================================
 * Pool Management
 * ============================================================================ */

/* Get buffer pool statistics */
void eb_buffer_get_stats(eb_buffer_pool *pool, eb_buffer_stats *stats);

/* Reset statistics */
void eb_buffer_reset_stats(eb_buffer_pool *pool);

/* Set pool size (evicts pages if shrinking) */
int eb_buffer_set_size(eb_buffer_pool *pool, size_t new_size);

/* Enable/disable background flusher */
void eb_buffer_set_flusher(eb_buffer_pool *pool, bool enable);

/* Get frame for page (NULL if not in pool) */
eb_buffer_frame *eb_buffer_get_frame(eb_buffer_pool *pool, eb_page_id page_id);

/* Check if page is in pool */
bool eb_buffer_contains(eb_buffer_pool *pool, eb_page_id page_id);

/* Prefetch pages (async load into buffer) */
void eb_buffer_prefetch(eb_buffer_pool *pool, eb_page_id start, int count);

#endif /* EBLITE_STORAGE_BUFFER_H */
