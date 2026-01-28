/*
 * EBLite - Memory Management
 *
 * Provides arena and pool allocators for efficient memory management:
 * - Arena: Fast bump allocation for query-lifetime objects
 * - Pool: Fixed-size object allocation with free list
 * - Reference counting for shared objects
 */

#ifndef EBLITE_CORE_MEMORY_H
#define EBLITE_CORE_MEMORY_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_arena eb_arena;
typedef struct eb_pool eb_pool;
typedef struct eb_refcnt eb_refcnt;

/* Memory statistics */
typedef struct eb_mem_stats {
    size_t total_allocated;
    size_t total_freed;
    size_t current_usage;
    size_t peak_usage;
    uint64_t allocation_count;
    uint64_t free_count;
} eb_mem_stats;

/* ============================================================================
 * Arena Allocator
 *
 * Fast bump-pointer allocation for temporary objects. Memory is freed all at
 * once when the arena is destroyed. Perfect for query execution contexts.
 * ============================================================================ */

/* Default arena block size (64KB) */
#define EB_ARENA_DEFAULT_BLOCK_SIZE (64 * 1024)

/* Create a new arena */
eb_arena *eb_arena_create(size_t block_size);

/* Create arena with default block size */
eb_arena *eb_arena_create_default(void);

/* Destroy arena and free all memory */
void eb_arena_destroy(eb_arena *arena);

/* Allocate memory from arena */
void *eb_arena_alloc(eb_arena *arena, size_t size);

/* Allocate aligned memory from arena */
void *eb_arena_alloc_aligned(eb_arena *arena, size_t size, size_t alignment);

/* Allocate zeroed memory from arena */
void *eb_arena_calloc(eb_arena *arena, size_t count, size_t size);

/* Duplicate string in arena */
char *eb_arena_strdup(eb_arena *arena, const char *str);

/* Duplicate string with length in arena */
char *eb_arena_strndup(eb_arena *arena, const char *str, size_t len);

/* Reset arena for reuse (keeps allocated blocks) */
void eb_arena_reset(eb_arena *arena);

/* Get arena memory usage */
size_t eb_arena_used(eb_arena *arena);

/* Get arena total capacity */
size_t eb_arena_capacity(eb_arena *arena);

/* ============================================================================
 * Pool Allocator
 *
 * Efficient allocation of fixed-size objects. Uses a free list for O(1)
 * allocation and deallocation. Good for pages, B+Tree nodes, etc.
 * ============================================================================ */

/* Create object pool */
eb_pool *eb_pool_create(size_t object_size, size_t initial_capacity);

/* Destroy pool */
void eb_pool_destroy(eb_pool *pool);

/* Allocate object from pool */
void *eb_pool_alloc(eb_pool *pool);

/* Return object to pool */
void eb_pool_free(eb_pool *pool, void *ptr);

/* Get number of allocated objects */
size_t eb_pool_count(eb_pool *pool);

/* Get pool capacity */
size_t eb_pool_capacity(eb_pool *pool);

/* Clear pool (mark all objects as free) */
void eb_pool_clear(eb_pool *pool);

/* ============================================================================
 * Reference Counting
 *
 * Thread-safe reference counting for shared objects.
 * ============================================================================ */

/* Reference counted object header */
struct eb_refcnt {
    volatile int32_t count;
    void (*destructor)(void *);
};

/* Initialize reference count */
void eb_refcnt_init(eb_refcnt *rc, void (*destructor)(void *));

/* Increment reference count */
void eb_refcnt_inc(eb_refcnt *rc);

/* Decrement reference count, call destructor if zero */
void eb_refcnt_dec(eb_refcnt *rc, void *obj);

/* Get current reference count */
int32_t eb_refcnt_get(eb_refcnt *rc);

/* ============================================================================
 * General Memory Functions
 * ============================================================================ */

/* Custom allocator interface */
typedef struct eb_allocator {
    void *(*malloc)(size_t size);
    void *(*calloc)(size_t count, size_t size);
    void *(*realloc)(void *ptr, size_t size);
    void (*free)(void *ptr);
} eb_allocator;

/* Set global allocator */
void eb_mem_set_allocator(const eb_allocator *alloc);

/* Get current allocator */
const eb_allocator *eb_mem_get_allocator(void);

/* Standard allocation functions (use configured allocator) */
void *eb_malloc(size_t size);
void *eb_calloc(size_t count, size_t size);
void *eb_realloc(void *ptr, size_t size);
void eb_free(void *ptr);

/* String duplication */
char *eb_strdup(const char *str);
char *eb_strndup(const char *str, size_t len);

/* Memory operations */
void *eb_memdup(const void *src, size_t size);

/* Get global memory statistics */
void eb_mem_get_stats(eb_mem_stats *stats);

/* Reset memory statistics */
void eb_mem_reset_stats(void);

/* Enable/disable memory tracking (for debugging) */
void eb_mem_set_tracking(bool enabled);

/* Check for memory leaks (returns count) */
size_t eb_mem_check_leaks(void);

/* ============================================================================
 * Alignment Utilities
 * ============================================================================ */

/* Align size up to alignment boundary */
static inline size_t eb_align_up(size_t size, size_t alignment) {
    return (size + alignment - 1) & ~(alignment - 1);
}

/* Check if pointer is aligned */
static inline bool eb_is_aligned(const void *ptr, size_t alignment) {
    return ((uintptr_t)ptr & (alignment - 1)) == 0;
}

/* Common alignments */
#define EB_ALIGN_PTR    sizeof(void *)
#define EB_ALIGN_8      8
#define EB_ALIGN_16     16
#define EB_ALIGN_32     32
#define EB_ALIGN_64     64
#define EB_ALIGN_CACHE  64  /* Typical cache line size */
#define EB_ALIGN_PAGE   4096

#endif /* EBLITE_CORE_MEMORY_H */
