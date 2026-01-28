/*
 * EBLite - Memory Management Implementation
 */

#include "memory.h"
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <assert.h>

/* ============================================================================
 * Global State
 * ============================================================================ */

/* Default allocator using system malloc */
static void *default_malloc(size_t size) { return malloc(size); }
static void *default_calloc(size_t count, size_t size) { return calloc(count, size); }
static void *default_realloc(void *ptr, size_t size) { return realloc(ptr, size); }
static void default_free(void *ptr) { free(ptr); }

static eb_allocator g_allocator = {
    .malloc = default_malloc,
    .calloc = default_calloc,
    .realloc = default_realloc,
    .free = default_free,
};

/* Memory statistics */
static eb_mem_stats g_stats = {0};
static pthread_mutex_t g_stats_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_tracking_enabled = false;

/* ============================================================================
 * Arena Implementation
 * ============================================================================ */

/* Arena block */
typedef struct eb_arena_block {
    struct eb_arena_block *next;
    size_t size;
    size_t used;
    char data[];  /* Flexible array member */
} eb_arena_block;

/* Arena structure */
struct eb_arena {
    eb_arena_block *current;
    eb_arena_block *first;
    size_t block_size;
    size_t total_allocated;
};

eb_arena *eb_arena_create(size_t block_size) {
    if (block_size < 256) {
        block_size = 256;
    }

    eb_arena *arena = g_allocator.malloc(sizeof(eb_arena));
    if (!arena) return NULL;

    /* Allocate first block */
    eb_arena_block *block = g_allocator.malloc(sizeof(eb_arena_block) + block_size);
    if (!block) {
        g_allocator.free(arena);
        return NULL;
    }

    block->next = NULL;
    block->size = block_size;
    block->used = 0;

    arena->current = block;
    arena->first = block;
    arena->block_size = block_size;
    arena->total_allocated = sizeof(eb_arena) + sizeof(eb_arena_block) + block_size;

    return arena;
}

eb_arena *eb_arena_create_default(void) {
    return eb_arena_create(EB_ARENA_DEFAULT_BLOCK_SIZE);
}

void eb_arena_destroy(eb_arena *arena) {
    if (!arena) return;

    eb_arena_block *block = arena->first;
    while (block) {
        eb_arena_block *next = block->next;
        g_allocator.free(block);
        block = next;
    }

    g_allocator.free(arena);
}

static eb_arena_block *arena_new_block(eb_arena *arena, size_t min_size) {
    size_t size = arena->block_size;
    if (size < min_size) {
        size = min_size;
    }

    eb_arena_block *block = g_allocator.malloc(sizeof(eb_arena_block) + size);
    if (!block) return NULL;

    block->next = NULL;
    block->size = size;
    block->used = 0;

    /* Link to current block */
    arena->current->next = block;
    arena->current = block;
    arena->total_allocated += sizeof(eb_arena_block) + size;

    return block;
}

void *eb_arena_alloc(eb_arena *arena, size_t size) {
    return eb_arena_alloc_aligned(arena, size, EB_ALIGN_PTR);
}

void *eb_arena_alloc_aligned(eb_arena *arena, size_t size, size_t alignment) {
    if (!arena || size == 0) return NULL;

    eb_arena_block *block = arena->current;

    /* Align the current position */
    size_t aligned_used = eb_align_up(block->used, alignment);
    size_t needed = aligned_used + size;

    /* Check if fits in current block */
    if (needed > block->size) {
        /* Need new block */
        block = arena_new_block(arena, size + alignment);
        if (!block) return NULL;
        aligned_used = eb_align_up(0, alignment);
        needed = aligned_used + size;
    }

    void *ptr = block->data + aligned_used;
    block->used = needed;

    return ptr;
}

void *eb_arena_calloc(eb_arena *arena, size_t count, size_t size) {
    size_t total = count * size;
    void *ptr = eb_arena_alloc(arena, total);
    if (ptr) {
        memset(ptr, 0, total);
    }
    return ptr;
}

char *eb_arena_strdup(eb_arena *arena, const char *str) {
    if (!str) return NULL;
    return eb_arena_strndup(arena, str, strlen(str));
}

char *eb_arena_strndup(eb_arena *arena, const char *str, size_t len) {
    if (!str) return NULL;

    char *copy = eb_arena_alloc(arena, len + 1);
    if (copy) {
        memcpy(copy, str, len);
        copy[len] = '\0';
    }
    return copy;
}

void eb_arena_reset(eb_arena *arena) {
    if (!arena) return;

    /* Reset all blocks but keep them allocated */
    eb_arena_block *block = arena->first;
    while (block) {
        block->used = 0;
        block = block->next;
    }
    arena->current = arena->first;
}

size_t eb_arena_used(eb_arena *arena) {
    if (!arena) return 0;

    size_t total = 0;
    eb_arena_block *block = arena->first;
    while (block) {
        total += block->used;
        block = block->next;
    }
    return total;
}

size_t eb_arena_capacity(eb_arena *arena) {
    if (!arena) return 0;

    size_t total = 0;
    eb_arena_block *block = arena->first;
    while (block) {
        total += block->size;
        block = block->next;
    }
    return total;
}

/* ============================================================================
 * Pool Implementation
 * ============================================================================ */

/* Free list node */
typedef struct eb_pool_node {
    struct eb_pool_node *next;
} eb_pool_node;

/* Pool chunk (grows as needed) */
typedef struct eb_pool_chunk {
    struct eb_pool_chunk *next;
    size_t capacity;
    char data[];
} eb_pool_chunk;

/* Pool structure */
struct eb_pool {
    eb_pool_node *free_list;
    eb_pool_chunk *chunks;
    size_t object_size;
    size_t chunk_capacity;
    size_t allocated_count;
    size_t total_capacity;
    pthread_mutex_t lock;
};

eb_pool *eb_pool_create(size_t object_size, size_t initial_capacity) {
    /* Object must be at least pointer-sized for free list */
    if (object_size < sizeof(eb_pool_node)) {
        object_size = sizeof(eb_pool_node);
    }

    /* Align object size */
    object_size = eb_align_up(object_size, EB_ALIGN_PTR);

    if (initial_capacity < 8) {
        initial_capacity = 8;
    }

    eb_pool *pool = g_allocator.calloc(1, sizeof(eb_pool));
    if (!pool) return NULL;

    /* Allocate initial chunk */
    size_t chunk_size = sizeof(eb_pool_chunk) + (object_size * initial_capacity);
    eb_pool_chunk *chunk = g_allocator.malloc(chunk_size);
    if (!chunk) {
        g_allocator.free(pool);
        return NULL;
    }

    chunk->next = NULL;
    chunk->capacity = initial_capacity;

    /* Build free list */
    eb_pool_node *prev = NULL;
    for (size_t i = 0; i < initial_capacity; i++) {
        eb_pool_node *node = (eb_pool_node *)(chunk->data + (i * object_size));
        node->next = prev;
        prev = node;
    }

    pool->free_list = prev;
    pool->chunks = chunk;
    pool->object_size = object_size;
    pool->chunk_capacity = initial_capacity;
    pool->allocated_count = 0;
    pool->total_capacity = initial_capacity;
    pthread_mutex_init(&pool->lock, NULL);

    return pool;
}

void eb_pool_destroy(eb_pool *pool) {
    if (!pool) return;

    /* Free all chunks */
    eb_pool_chunk *chunk = pool->chunks;
    while (chunk) {
        eb_pool_chunk *next = chunk->next;
        g_allocator.free(chunk);
        chunk = next;
    }

    pthread_mutex_destroy(&pool->lock);
    g_allocator.free(pool);
}

static bool pool_grow(eb_pool *pool) {
    /* Double the chunk capacity */
    size_t new_capacity = pool->chunk_capacity * 2;
    size_t chunk_size = sizeof(eb_pool_chunk) + (pool->object_size * new_capacity);

    eb_pool_chunk *chunk = g_allocator.malloc(chunk_size);
    if (!chunk) return false;

    chunk->capacity = new_capacity;
    chunk->next = pool->chunks;
    pool->chunks = chunk;

    /* Build free list for new chunk */
    eb_pool_node *prev = pool->free_list;
    for (size_t i = 0; i < new_capacity; i++) {
        eb_pool_node *node = (eb_pool_node *)(chunk->data + (i * pool->object_size));
        node->next = prev;
        prev = node;
    }

    pool->free_list = prev;
    pool->total_capacity += new_capacity;
    pool->chunk_capacity = new_capacity;

    return true;
}

void *eb_pool_alloc(eb_pool *pool) {
    if (!pool) return NULL;

    pthread_mutex_lock(&pool->lock);

    /* Grow if empty */
    if (!pool->free_list) {
        if (!pool_grow(pool)) {
            pthread_mutex_unlock(&pool->lock);
            return NULL;
        }
    }

    /* Pop from free list */
    eb_pool_node *node = pool->free_list;
    pool->free_list = node->next;
    pool->allocated_count++;

    pthread_mutex_unlock(&pool->lock);

    /* Clear the memory (node was used for free list) */
    memset(node, 0, pool->object_size);

    return node;
}

void eb_pool_free(eb_pool *pool, void *ptr) {
    if (!pool || !ptr) return;

    pthread_mutex_lock(&pool->lock);

    /* Push to free list */
    eb_pool_node *node = ptr;
    node->next = pool->free_list;
    pool->free_list = node;
    pool->allocated_count--;

    pthread_mutex_unlock(&pool->lock);
}

size_t eb_pool_count(eb_pool *pool) {
    if (!pool) return 0;
    return pool->allocated_count;
}

size_t eb_pool_capacity(eb_pool *pool) {
    if (!pool) return 0;
    return pool->total_capacity;
}

void eb_pool_clear(eb_pool *pool) {
    if (!pool) return;

    pthread_mutex_lock(&pool->lock);

    /* Rebuild free list from all chunks */
    eb_pool_node *prev = NULL;
    eb_pool_chunk *chunk = pool->chunks;

    while (chunk) {
        for (size_t i = 0; i < chunk->capacity; i++) {
            eb_pool_node *node = (eb_pool_node *)(chunk->data + (i * pool->object_size));
            node->next = prev;
            prev = node;
        }
        chunk = chunk->next;
    }

    pool->free_list = prev;
    pool->allocated_count = 0;

    pthread_mutex_unlock(&pool->lock);
}

/* ============================================================================
 * Reference Counting Implementation
 * ============================================================================ */

void eb_refcnt_init(eb_refcnt *rc, void (*destructor)(void *)) {
    if (!rc) return;
    atomic_store(&rc->count, 1);
    rc->destructor = destructor;
}

void eb_refcnt_inc(eb_refcnt *rc) {
    if (!rc) return;
    atomic_fetch_add(&rc->count, 1);
}

void eb_refcnt_dec(eb_refcnt *rc, void *obj) {
    if (!rc) return;

    int32_t prev = atomic_fetch_sub(&rc->count, 1);
    if (prev == 1) {
        /* Reference count reached zero */
        if (rc->destructor) {
            rc->destructor(obj);
        }
    }
}

int32_t eb_refcnt_get(eb_refcnt *rc) {
    if (!rc) return 0;
    return atomic_load(&rc->count);
}

/* ============================================================================
 * General Memory Functions
 * ============================================================================ */

void eb_mem_set_allocator(const eb_allocator *alloc) {
    if (alloc) {
        g_allocator = *alloc;
    }
}

const eb_allocator *eb_mem_get_allocator(void) {
    return &g_allocator;
}

static void update_stats_alloc(size_t size) {
    if (!g_tracking_enabled) return;

    pthread_mutex_lock(&g_stats_lock);
    g_stats.total_allocated += size;
    g_stats.current_usage += size;
    g_stats.allocation_count++;
    if (g_stats.current_usage > g_stats.peak_usage) {
        g_stats.peak_usage = g_stats.current_usage;
    }
    pthread_mutex_unlock(&g_stats_lock);
}

static void update_stats_free(size_t size) {
    if (!g_tracking_enabled) return;

    pthread_mutex_lock(&g_stats_lock);
    g_stats.total_freed += size;
    g_stats.current_usage -= size;
    g_stats.free_count++;
    pthread_mutex_unlock(&g_stats_lock);
}

void *eb_malloc(size_t size) {
    void *ptr = g_allocator.malloc(size);
    if (ptr && g_tracking_enabled) {
        update_stats_alloc(size);
    }
    return ptr;
}

void *eb_calloc(size_t count, size_t size) {
    void *ptr = g_allocator.calloc(count, size);
    if (ptr && g_tracking_enabled) {
        update_stats_alloc(count * size);
    }
    return ptr;
}

void *eb_realloc(void *ptr, size_t size) {
    /* Note: tracking for realloc is approximate */
    return g_allocator.realloc(ptr, size);
}

void eb_free(void *ptr) {
    if (ptr) {
        g_allocator.free(ptr);
    }
}

char *eb_strdup(const char *str) {
    if (!str) return NULL;
    size_t len = strlen(str);
    char *copy = eb_malloc(len + 1);
    if (copy) {
        memcpy(copy, str, len + 1);
    }
    return copy;
}

char *eb_strndup(const char *str, size_t len) {
    if (!str) return NULL;

    /* Find actual length */
    size_t actual = 0;
    while (actual < len && str[actual]) {
        actual++;
    }

    char *copy = eb_malloc(actual + 1);
    if (copy) {
        memcpy(copy, str, actual);
        copy[actual] = '\0';
    }
    return copy;
}

void *eb_memdup(const void *src, size_t size) {
    if (!src || size == 0) return NULL;

    void *copy = eb_malloc(size);
    if (copy) {
        memcpy(copy, src, size);
    }
    return copy;
}

void eb_mem_get_stats(eb_mem_stats *stats) {
    if (!stats) return;

    pthread_mutex_lock(&g_stats_lock);
    *stats = g_stats;
    pthread_mutex_unlock(&g_stats_lock);
}

void eb_mem_reset_stats(void) {
    pthread_mutex_lock(&g_stats_lock);
    memset(&g_stats, 0, sizeof(g_stats));
    pthread_mutex_unlock(&g_stats_lock);
}

void eb_mem_set_tracking(bool enabled) {
    g_tracking_enabled = enabled;
}

size_t eb_mem_check_leaks(void) {
    pthread_mutex_lock(&g_stats_lock);
    size_t leaks = g_stats.current_usage;
    pthread_mutex_unlock(&g_stats_lock);
    return leaks;
}
