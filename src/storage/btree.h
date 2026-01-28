/*
 * EBLite - B+Tree Index
 *
 * B+Tree implementation for indexes with:
 * - Variable-length keys with prefix compression
 * - High fanout optimized for 16KB pages
 * - Concurrent access with latch crabbing
 * - Range scans with iterator
 * - Bulk loading support
 */

#ifndef EBLITE_STORAGE_BTREE_H
#define EBLITE_STORAGE_BTREE_H

#include "page.h"
#include "buffer.h"
#include <stdint.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_btree eb_btree;
typedef struct eb_btree_cursor eb_btree_cursor;

/* B+Tree configuration */
typedef struct eb_btree_config {
    size_t max_key_size;        /* Maximum key size (default: 1024) */
    bool unique;                /* Enforce unique keys */
    bool allow_duplicates;      /* Allow duplicate keys */
    int (*key_compare)(const void *a, size_t a_len,
                       const void *b, size_t b_len);  /* Key comparator */
} eb_btree_config;

/* Default configuration */
#define EB_BTREE_MAX_KEY_SIZE   1024

/* Key-value pair */
typedef struct eb_btree_entry {
    const void *key;
    size_t key_len;
    const void *value;
    size_t value_len;
} eb_btree_entry;

/* Search result */
typedef enum eb_btree_search_result {
    EB_BTREE_FOUND = 0,         /* Exact match found */
    EB_BTREE_NOT_FOUND,         /* Key not found */
    EB_BTREE_GREATER,           /* Found key greater than search key */
} eb_btree_search_result;

/* B+Tree statistics */
typedef struct eb_btree_stats {
    uint64_t key_count;         /* Total number of keys */
    uint32_t height;            /* Tree height */
    uint32_t leaf_pages;        /* Number of leaf pages */
    uint32_t internal_pages;    /* Number of internal pages */
    double fill_factor;         /* Average page fill factor */
    uint64_t lookups;           /* Total lookups */
    uint64_t inserts;           /* Total inserts */
    uint64_t deletes;           /* Total deletes */
    uint64_t splits;            /* Page splits */
    uint64_t merges;            /* Page merges */
} eb_btree_stats;

/* ============================================================================
 * B+Tree Lifecycle
 * ============================================================================ */

/* Create new B+Tree */
eb_btree *eb_btree_create(eb_buffer_pool *pool, const eb_btree_config *config);

/* Open existing B+Tree by root page */
eb_btree *eb_btree_open(eb_buffer_pool *pool, eb_page_id root_page,
                         const eb_btree_config *config);

/* Close B+Tree (does not delete pages) */
void eb_btree_close(eb_btree *tree);

/* Get root page ID */
eb_page_id eb_btree_root(eb_btree *tree);

/* Drop B+Tree (delete all pages) */
int eb_btree_drop(eb_btree *tree);

/* ============================================================================
 * Point Operations
 * ============================================================================ */

/* Search for key */
eb_btree_search_result eb_btree_search(eb_btree *tree,
                                        const void *key, size_t key_len,
                                        void *value_out, size_t *value_len_out);

/* Insert key-value pair */
int eb_btree_insert(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len);

/* Update existing key */
int eb_btree_update(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len);

/* Upsert (insert or update) */
int eb_btree_upsert(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len);

/* Delete key */
int eb_btree_delete(eb_btree *tree,
                    const void *key, size_t key_len);

/* Check if key exists */
bool eb_btree_contains(eb_btree *tree,
                       const void *key, size_t key_len);

/* ============================================================================
 * Range Operations (Cursor)
 * ============================================================================ */

/* Create cursor at minimum key */
eb_btree_cursor *eb_btree_cursor_min(eb_btree *tree);

/* Create cursor at maximum key */
eb_btree_cursor *eb_btree_cursor_max(eb_btree *tree);

/* Create cursor at specific key (or next greater) */
eb_btree_cursor *eb_btree_cursor_seek(eb_btree *tree,
                                       const void *key, size_t key_len);

/* Create cursor for range [start, end) */
eb_btree_cursor *eb_btree_cursor_range(eb_btree *tree,
                                        const void *start_key, size_t start_len,
                                        const void *end_key, size_t end_len);

/* Move to next entry */
bool eb_btree_cursor_next(eb_btree_cursor *cursor);

/* Move to previous entry */
bool eb_btree_cursor_prev(eb_btree_cursor *cursor);

/* Get current entry */
bool eb_btree_cursor_get(eb_btree_cursor *cursor, eb_btree_entry *entry);

/* Check if cursor is valid */
bool eb_btree_cursor_valid(eb_btree_cursor *cursor);

/* Close cursor */
void eb_btree_cursor_close(eb_btree_cursor *cursor);

/* ============================================================================
 * Bulk Operations
 * ============================================================================ */

/* Bulk loader for efficient initial loading */
typedef struct eb_btree_bulk_loader eb_btree_bulk_loader;

/* Create bulk loader (keys must be inserted in sorted order) */
eb_btree_bulk_loader *eb_btree_bulk_loader_create(eb_buffer_pool *pool,
                                                    const eb_btree_config *config);

/* Add entry to bulk loader (must be in sorted order) */
int eb_btree_bulk_loader_add(eb_btree_bulk_loader *loader,
                              const void *key, size_t key_len,
                              const void *value, size_t value_len);

/* Finish bulk loading and return B+Tree */
eb_btree *eb_btree_bulk_loader_finish(eb_btree_bulk_loader *loader);

/* Cancel bulk loading */
void eb_btree_bulk_loader_cancel(eb_btree_bulk_loader *loader);

/* ============================================================================
 * Utilities
 * ============================================================================ */

/* Get statistics */
void eb_btree_get_stats(eb_btree *tree, eb_btree_stats *stats);

/* Reset statistics */
void eb_btree_reset_stats(eb_btree *tree);

/* Verify B+Tree structure */
int eb_btree_verify(eb_btree *tree);

/* Print B+Tree structure (for debugging) */
void eb_btree_print(eb_btree *tree);

/* Count entries */
uint64_t eb_btree_count(eb_btree *tree);

/* Default key comparator (memcmp-based) */
int eb_btree_memcmp(const void *a, size_t a_len,
                    const void *b, size_t b_len);

/* Integer key comparator */
int eb_btree_intcmp(const void *a, size_t a_len,
                    const void *b, size_t b_len);

/* ============================================================================
 * Internal Page Layout
 *
 * Leaf Page:
 * [Header][Slot0][Slot1]...[SlotN]...[free]...[RecN]...[Rec1][Rec0]
 *
 * Each leaf record:
 * [key_len:2][value_len:2][key:key_len][value:value_len]
 *
 * Internal Page:
 * [Header][child0][key0][child1][key1]...[keyN-1][childN]
 *
 * child = page_id, key = separator key
 * ============================================================================ */

/* Minimum keys before merge */
#define EB_BTREE_MIN_KEYS 2

/* Leaf page entry header */
typedef struct eb_btree_leaf_entry {
    uint16_t key_len;
    uint16_t value_len;
    /* Followed by: key[key_len], value[value_len] */
} eb_btree_leaf_entry;

/* Internal page entry */
typedef struct eb_btree_internal_entry {
    eb_page_id child;
    uint16_t key_len;
    /* Followed by: key[key_len] */
} eb_btree_internal_entry;

#endif /* EBLITE_STORAGE_BTREE_H */
