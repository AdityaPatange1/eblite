/*
 * EBLite - B+Tree Index Implementation
 */

#include "btree.h"
#include "../core/memory.h"
#include "../core/error.h"
#include <string.h>
#include <stdatomic.h>

/* ============================================================================
 * Internal Structures
 * ============================================================================ */

struct eb_btree {
    eb_buffer_pool *pool;
    eb_btree_config config;
    eb_page_id root_page;
    uint32_t height;

    /* Statistics */
    atomic_uint_fast64_t key_count;
    atomic_uint_fast64_t lookups;
    atomic_uint_fast64_t inserts;
    atomic_uint_fast64_t deletes;
    atomic_uint_fast64_t splits;
    atomic_uint_fast64_t merges;

    pthread_rwlock_t tree_lock;
};

struct eb_btree_cursor {
    eb_btree *tree;
    eb_page_id current_page;
    uint16_t current_slot;
    bool valid;
    bool forward;

    /* Range bounds */
    void *end_key;
    size_t end_key_len;
    bool has_end;

    /* Current entry cache */
    void *cached_key;
    size_t cached_key_len;
    void *cached_value;
    size_t cached_value_len;
};

struct eb_btree_bulk_loader {
    eb_buffer_pool *pool;
    eb_btree_config config;

    /* Current leaf being filled */
    eb_page_id current_leaf;
    eb_page *leaf_page;

    /* Stack for building internal nodes */
    struct {
        eb_page_id page_id;
        eb_page *page;
    } level_stack[32];
    int level_count;

    /* Statistics */
    uint64_t entry_count;
    eb_page_id root_page;
};

/* ============================================================================
 * Helper Functions
 * ============================================================================ */

static int default_compare(const void *a, size_t a_len,
                           const void *b, size_t b_len) {
    size_t min_len = a_len < b_len ? a_len : b_len;
    int cmp = memcmp(a, b, min_len);
    if (cmp != 0) return cmp;
    if (a_len < b_len) return -1;
    if (a_len > b_len) return 1;
    return 0;
}

int eb_btree_memcmp(const void *a, size_t a_len,
                    const void *b, size_t b_len) {
    return default_compare(a, a_len, b, b_len);
}

int eb_btree_intcmp(const void *a, size_t a_len,
                    const void *b, size_t b_len) {
    if (a_len != sizeof(int64_t) || b_len != sizeof(int64_t)) {
        return default_compare(a, a_len, b, b_len);
    }
    int64_t va, vb;
    memcpy(&va, a, sizeof(va));
    memcpy(&vb, b, sizeof(vb));
    if (va < vb) return -1;
    if (va > vb) return 1;
    return 0;
}

static inline int compare_keys(eb_btree *tree,
                               const void *a, size_t a_len,
                               const void *b, size_t b_len) {
    if (tree->config.key_compare) {
        return tree->config.key_compare(a, a_len, b, b_len);
    }
    return default_compare(a, a_len, b, b_len);
}

static bool is_leaf(eb_page *page) {
    return page->header.page_type == EB_PAGE_BTREE_LEAF;
}

/* Get entry from leaf page */
static eb_btree_leaf_entry *get_leaf_entry(eb_page *page, uint16_t slot) {
    if (slot >= page->header.slot_count) return NULL;
    eb_page_slot *s = eb_page_get_slot(page, slot);
    if (s->offset == 0) return NULL;
    return (eb_btree_leaf_entry *)(page->data + s->offset);
}

static const void *leaf_entry_key(eb_btree_leaf_entry *entry) {
    return (const uint8_t *)entry + sizeof(eb_btree_leaf_entry);
}

static const void *leaf_entry_value(eb_btree_leaf_entry *entry) {
    return (const uint8_t *)entry + sizeof(eb_btree_leaf_entry) + entry->key_len;
}

/* Binary search in leaf page */
static int leaf_search(eb_btree *tree, eb_page *page,
                       const void *key, size_t key_len,
                       uint16_t *slot_out) {
    if (page->header.slot_count == 0) {
        *slot_out = 0;
        return -1;
    }

    int lo = 0;
    int hi = page->header.slot_count - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        eb_btree_leaf_entry *entry = get_leaf_entry(page, mid);
        if (!entry) {
            *slot_out = mid;
            return -1;
        }

        int cmp = compare_keys(tree, key, key_len,
                               leaf_entry_key(entry), entry->key_len);

        if (cmp == 0) {
            *slot_out = mid;
            return 0;
        } else if (cmp < 0) {
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }

    *slot_out = lo;
    return -1;
}

/* Get child page ID from internal node */
static eb_page_id get_child(eb_page *page, int index) {
    if (index < 0 || index > page->header.slot_count) {
        return EB_PAGE_INVALID;
    }

    /* Layout: [child0][key0][child1][key1]...[keyN-1][childN] */
    uint8_t *p = page->data;
    eb_page_id child;
    memcpy(&child, p + index * (sizeof(eb_page_id) + sizeof(uint16_t) + 256),
           sizeof(eb_page_id));  /* Simplified - actual layout varies */
    return child;
}

/* Search internal node for child index */
static int internal_search(eb_btree *tree, eb_page *page,
                           const void *key, size_t key_len) {
    int count = page->header.slot_count;
    if (count == 0) return 0;

    /* Binary search through keys */
    int lo = 0;
    int hi = count - 1;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;

        /* Get key at position mid */
        /* Simplified - actual implementation needs proper key extraction */
        uint8_t *p = page->data + mid * 256;  /* Placeholder */
        uint16_t klen;
        memcpy(&klen, p + sizeof(eb_page_id), sizeof(klen));

        int cmp = compare_keys(tree, key, key_len,
                               p + sizeof(eb_page_id) + sizeof(uint16_t), klen);

        if (cmp < 0) {
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }

    return lo;
}

/* Find leaf page for key */
static eb_page_id find_leaf(eb_btree *tree, const void *key, size_t key_len) {
    eb_page_id page_id = tree->root_page;

    for (uint32_t level = 0; level < tree->height; level++) {
        eb_page *page = eb_buffer_fetch_page(tree->pool, page_id, false);
        if (!page) return EB_PAGE_INVALID;

        if (is_leaf(page)) {
            eb_buffer_unpin_page(tree->pool, page_id, false);
            return page_id;
        }

        int child_idx = internal_search(tree, page, key, key_len);
        eb_page_id child = get_child(page, child_idx);

        eb_buffer_unpin_page(tree->pool, page_id, false);
        page_id = child;
    }

    return page_id;
}

/* Insert into leaf page (may need split) */
static int leaf_insert(eb_btree *tree, eb_page_id page_id,
                       const void *key, size_t key_len,
                       const void *value, size_t value_len,
                       eb_page_id *new_page_out, void **split_key_out,
                       size_t *split_key_len_out) {
    eb_page *page = eb_buffer_fetch_page(tree->pool, page_id, true);
    if (!page) return EB_ERROR(EB_IOERR, "Cannot fetch page");

    *new_page_out = EB_PAGE_INVALID;

    /* Find insertion position */
    uint16_t slot;
    int found = leaf_search(tree, page, key, key_len, &slot);

    if (found == 0 && tree->config.unique) {
        eb_buffer_unpin_page(tree->pool, page_id, false);
        return EB_ERROR(EB_EXISTS, "Duplicate key");
    }

    /* Calculate entry size */
    size_t entry_size = sizeof(eb_btree_leaf_entry) + key_len + value_len;

    /* Check if page has space */
    if (eb_page_free_space(page) >= entry_size + sizeof(eb_page_slot)) {
        /* Insert directly */
        uint8_t *buf = eb_malloc(entry_size);
        eb_btree_leaf_entry *entry = (eb_btree_leaf_entry *)buf;
        entry->key_len = key_len;
        entry->value_len = value_len;
        memcpy(buf + sizeof(eb_btree_leaf_entry), key, key_len);
        memcpy(buf + sizeof(eb_btree_leaf_entry) + key_len, value, value_len);

        /* Shift slots if needed */
        /* TODO: Proper slot insertion */

        uint16_t new_slot;
        int err = eb_page_insert_record(page, buf, entry_size, &new_slot);
        eb_free(buf);

        if (err != EB_OK) {
            eb_buffer_unpin_page(tree->pool, page_id, false);
            return err;
        }

        page->header.slot_count++;
        atomic_fetch_add(&tree->key_count, 1);

        eb_buffer_unpin_page(tree->pool, page_id, true);
        return EB_OK;
    }

    /* Need to split page */
    eb_page_id new_page_id;
    eb_page *new_page = eb_buffer_new_page(tree->pool, &new_page_id,
                                            EB_PAGE_BTREE_LEAF);
    if (!new_page) {
        eb_buffer_unpin_page(tree->pool, page_id, false);
        return EB_ERROR(EB_NOMEM, "Cannot allocate new page");
    }

    /* Split point (move half the entries to new page) */
    uint16_t split_point = page->header.slot_count / 2;

    /* Copy entries to new page */
    for (uint16_t i = split_point; i < page->header.slot_count; i++) {
        eb_btree_leaf_entry *entry = get_leaf_entry(page, i);
        if (entry) {
            size_t sz = sizeof(eb_btree_leaf_entry) + entry->key_len + entry->value_len;
            uint16_t new_slot;
            eb_page_insert_record(new_page, entry, sz, &new_slot);
        }
    }

    /* Remove entries from old page */
    for (uint16_t i = page->header.slot_count - 1; i >= split_point; i--) {
        eb_page_delete_record(page, i);
        page->header.slot_count--;
    }

    /* Link pages */
    new_page->header.next_page = page->header.next_page;
    new_page->header.prev_page = page_id;
    page->header.next_page = new_page_id;

    /* Get split key */
    eb_btree_leaf_entry *first_new = get_leaf_entry(new_page, 0);
    if (first_new && split_key_out) {
        *split_key_out = eb_memdup(leaf_entry_key(first_new), first_new->key_len);
        *split_key_len_out = first_new->key_len;
    }

    /* Insert the new entry into appropriate page */
    if (compare_keys(tree, key, key_len,
                     leaf_entry_key(first_new), first_new->key_len) < 0) {
        /* Insert into original page */
        uint8_t *buf = eb_malloc(entry_size);
        eb_btree_leaf_entry *entry = (eb_btree_leaf_entry *)buf;
        entry->key_len = key_len;
        entry->value_len = value_len;
        memcpy(buf + sizeof(eb_btree_leaf_entry), key, key_len);
        memcpy(buf + sizeof(eb_btree_leaf_entry) + key_len, value, value_len);
        uint16_t new_slot;
        eb_page_insert_record(page, buf, entry_size, &new_slot);
        page->header.slot_count++;
        eb_free(buf);
    } else {
        /* Insert into new page */
        uint8_t *buf = eb_malloc(entry_size);
        eb_btree_leaf_entry *entry = (eb_btree_leaf_entry *)buf;
        entry->key_len = key_len;
        entry->value_len = value_len;
        memcpy(buf + sizeof(eb_btree_leaf_entry), key, key_len);
        memcpy(buf + sizeof(eb_btree_leaf_entry) + key_len, value, value_len);
        uint16_t new_slot;
        eb_page_insert_record(new_page, buf, entry_size, &new_slot);
        new_page->header.slot_count++;
        eb_free(buf);
    }

    *new_page_out = new_page_id;
    atomic_fetch_add(&tree->key_count, 1);
    atomic_fetch_add(&tree->splits, 1);

    eb_buffer_unpin_page(tree->pool, new_page_id, true);
    eb_buffer_unpin_page(tree->pool, page_id, true);

    return EB_OK;
}

/* ============================================================================
 * Public API Implementation
 * ============================================================================ */

eb_btree *eb_btree_create(eb_buffer_pool *pool, const eb_btree_config *config) {
    if (!pool) {
        EB_ERROR(EB_ERROR, "Invalid buffer pool");
        return NULL;
    }

    eb_btree *tree = eb_calloc(1, sizeof(eb_btree));
    if (!tree) {
        EB_ERROR_OOM();
        return NULL;
    }

    tree->pool = pool;
    if (config) {
        tree->config = *config;
    }
    if (tree->config.max_key_size == 0) {
        tree->config.max_key_size = EB_BTREE_MAX_KEY_SIZE;
    }

    /* Create root page (initially a leaf) */
    eb_page *root = eb_buffer_new_page(pool, &tree->root_page,
                                        EB_PAGE_BTREE_LEAF);
    if (!root) {
        eb_free(tree);
        EB_ERROR(EB_NOMEM, "Cannot create root page");
        return NULL;
    }

    root->header.flags |= EB_PAGE_FLAG_ROOT | EB_PAGE_FLAG_LEAF;
    eb_buffer_unpin_page(pool, tree->root_page, true);

    tree->height = 1;
    pthread_rwlock_init(&tree->tree_lock, NULL);

    return tree;
}

eb_btree *eb_btree_open(eb_buffer_pool *pool, eb_page_id root_page,
                         const eb_btree_config *config) {
    if (!pool || root_page == EB_PAGE_INVALID) {
        EB_ERROR(EB_ERROR, "Invalid arguments");
        return NULL;
    }

    eb_btree *tree = eb_calloc(1, sizeof(eb_btree));
    if (!tree) {
        EB_ERROR_OOM();
        return NULL;
    }

    tree->pool = pool;
    tree->root_page = root_page;
    if (config) {
        tree->config = *config;
    }

    /* Verify root page */
    eb_page *root = eb_buffer_fetch_page(pool, root_page, false);
    if (!root) {
        eb_free(tree);
        EB_ERROR(EB_CORRUPT, "Cannot read root page");
        return NULL;
    }

    if (root->header.page_type != EB_PAGE_BTREE_LEAF &&
        root->header.page_type != EB_PAGE_BTREE_INTERNAL) {
        eb_buffer_unpin_page(pool, root_page, false);
        eb_free(tree);
        EB_ERROR(EB_CORRUPT, "Invalid root page type");
        return NULL;
    }

    /* Calculate height by traversing to leaf */
    tree->height = 1;
    eb_page_id page_id = root_page;
    while (!is_leaf(root)) {
        eb_page_id child = get_child(root, 0);
        eb_buffer_unpin_page(pool, page_id, false);

        if (child == EB_PAGE_INVALID) break;

        page_id = child;
        root = eb_buffer_fetch_page(pool, page_id, false);
        if (!root) break;

        tree->height++;
    }
    if (root) {
        eb_buffer_unpin_page(pool, page_id, false);
    }

    pthread_rwlock_init(&tree->tree_lock, NULL);

    return tree;
}

void eb_btree_close(eb_btree *tree) {
    if (!tree) return;
    pthread_rwlock_destroy(&tree->tree_lock);
    eb_free(tree);
}

eb_page_id eb_btree_root(eb_btree *tree) {
    return tree ? tree->root_page : EB_PAGE_INVALID;
}

eb_btree_search_result eb_btree_search(eb_btree *tree,
                                        const void *key, size_t key_len,
                                        void *value_out, size_t *value_len_out) {
    if (!tree || !key) return EB_BTREE_NOT_FOUND;

    pthread_rwlock_rdlock(&tree->tree_lock);
    atomic_fetch_add(&tree->lookups, 1);

    eb_page_id leaf_id = find_leaf(tree, key, key_len);
    if (leaf_id == EB_PAGE_INVALID) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_BTREE_NOT_FOUND;
    }

    eb_page *leaf = eb_buffer_fetch_page(tree->pool, leaf_id, false);
    if (!leaf) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_BTREE_NOT_FOUND;
    }

    uint16_t slot;
    int found = leaf_search(tree, leaf, key, key_len, &slot);

    eb_btree_search_result result;
    if (found == 0) {
        eb_btree_leaf_entry *entry = get_leaf_entry(leaf, slot);
        if (entry && value_out) {
            size_t copy_len = entry->value_len;
            if (value_len_out && *value_len_out < copy_len) {
                copy_len = *value_len_out;
            }
            memcpy(value_out, leaf_entry_value(entry), copy_len);
            if (value_len_out) *value_len_out = entry->value_len;
        }
        result = EB_BTREE_FOUND;
    } else if (slot < leaf->header.slot_count) {
        result = EB_BTREE_GREATER;
    } else {
        result = EB_BTREE_NOT_FOUND;
    }

    eb_buffer_unpin_page(tree->pool, leaf_id, false);
    pthread_rwlock_unlock(&tree->tree_lock);

    return result;
}

int eb_btree_insert(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len) {
    if (!tree || !key || key_len == 0) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    if (key_len > tree->config.max_key_size) {
        return EB_ERROR(EB_TOOBIG, "Key too large");
    }

    pthread_rwlock_wrlock(&tree->tree_lock);
    atomic_fetch_add(&tree->inserts, 1);

    eb_page_id leaf_id = find_leaf(tree, key, key_len);
    if (leaf_id == EB_PAGE_INVALID) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_CORRUPT, "Cannot find leaf");
    }

    eb_page_id new_page;
    void *split_key = NULL;
    size_t split_key_len = 0;

    int err = leaf_insert(tree, leaf_id, key, key_len, value, value_len,
                          &new_page, &split_key, &split_key_len);

    if (err == EB_OK && new_page != EB_PAGE_INVALID) {
        /* Handle split - need to insert into parent */
        /* TODO: Propagate split up the tree */

        if (tree->height == 1) {
            /* Create new root */
            eb_page_id new_root_id;
            eb_page *new_root = eb_buffer_new_page(tree->pool, &new_root_id,
                                                    EB_PAGE_BTREE_INTERNAL);
            if (new_root) {
                new_root->header.flags |= EB_PAGE_FLAG_ROOT;
                /* Add pointers to old root and new page */
                /* TODO: Proper internal node setup */
                tree->root_page = new_root_id;
                tree->height++;
                eb_buffer_unpin_page(tree->pool, new_root_id, true);
            }
        }

        eb_free(split_key);
    }

    pthread_rwlock_unlock(&tree->tree_lock);
    return err;
}

int eb_btree_delete(eb_btree *tree,
                    const void *key, size_t key_len) {
    if (!tree || !key) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    pthread_rwlock_wrlock(&tree->tree_lock);
    atomic_fetch_add(&tree->deletes, 1);

    eb_page_id leaf_id = find_leaf(tree, key, key_len);
    if (leaf_id == EB_PAGE_INVALID) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_NOTFOUND, "Key not found");
    }

    eb_page *leaf = eb_buffer_fetch_page(tree->pool, leaf_id, true);
    if (!leaf) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_IOERR, "Cannot fetch leaf");
    }

    uint16_t slot;
    int found = leaf_search(tree, leaf, key, key_len, &slot);

    if (found != 0) {
        eb_buffer_unpin_page(tree->pool, leaf_id, false);
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_NOTFOUND, "Key not found");
    }

    eb_page_delete_record(leaf, slot);
    leaf->header.slot_count--;
    atomic_fetch_sub(&tree->key_count, 1);

    /* TODO: Handle underflow and merge */

    eb_buffer_unpin_page(tree->pool, leaf_id, true);
    pthread_rwlock_unlock(&tree->tree_lock);

    return EB_OK;
}

bool eb_btree_contains(eb_btree *tree,
                       const void *key, size_t key_len) {
    return eb_btree_search(tree, key, key_len, NULL, NULL) == EB_BTREE_FOUND;
}

int eb_btree_update(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len) {
    if (!tree || !key) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    pthread_rwlock_wrlock(&tree->tree_lock);

    eb_page_id leaf_id = find_leaf(tree, key, key_len);
    if (leaf_id == EB_PAGE_INVALID) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_NOTFOUND, "Key not found");
    }

    eb_page *leaf = eb_buffer_fetch_page(tree->pool, leaf_id, true);
    if (!leaf) {
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_IOERR, "Cannot fetch leaf");
    }

    uint16_t slot;
    int found = leaf_search(tree, leaf, key, key_len, &slot);

    if (found != 0) {
        eb_buffer_unpin_page(tree->pool, leaf_id, false);
        pthread_rwlock_unlock(&tree->tree_lock);
        return EB_ERROR(EB_NOTFOUND, "Key not found");
    }

    /* Create new entry */
    size_t entry_size = sizeof(eb_btree_leaf_entry) + key_len + value_len;
    uint8_t *buf = eb_malloc(entry_size);
    eb_btree_leaf_entry *entry = (eb_btree_leaf_entry *)buf;
    entry->key_len = key_len;
    entry->value_len = value_len;
    memcpy(buf + sizeof(eb_btree_leaf_entry), key, key_len);
    memcpy(buf + sizeof(eb_btree_leaf_entry) + key_len, value, value_len);

    int err = eb_page_update_record(leaf, slot, buf, entry_size);
    eb_free(buf);

    eb_buffer_unpin_page(tree->pool, leaf_id, err == EB_OK);
    pthread_rwlock_unlock(&tree->tree_lock);

    return err;
}

int eb_btree_upsert(eb_btree *tree,
                    const void *key, size_t key_len,
                    const void *value, size_t value_len) {
    int err = eb_btree_update(tree, key, key_len, value, value_len);
    if (err == EB_NOTFOUND) {
        err = eb_btree_insert(tree, key, key_len, value, value_len);
    }
    return err;
}

/* Cursor implementation */
eb_btree_cursor *eb_btree_cursor_min(eb_btree *tree) {
    if (!tree) return NULL;

    eb_btree_cursor *cursor = eb_calloc(1, sizeof(eb_btree_cursor));
    if (!cursor) return NULL;

    cursor->tree = tree;
    cursor->forward = true;

    /* Find leftmost leaf */
    eb_page_id page_id = tree->root_page;
    while (true) {
        eb_page *page = eb_buffer_fetch_page(tree->pool, page_id, false);
        if (!page) break;

        if (is_leaf(page)) {
            cursor->current_page = page_id;
            cursor->current_slot = 0;
            cursor->valid = page->header.slot_count > 0;
            eb_buffer_unpin_page(tree->pool, page_id, false);
            break;
        }

        eb_page_id child = get_child(page, 0);
        eb_buffer_unpin_page(tree->pool, page_id, false);

        if (child == EB_PAGE_INVALID) break;
        page_id = child;
    }

    return cursor;
}

eb_btree_cursor *eb_btree_cursor_seek(eb_btree *tree,
                                       const void *key, size_t key_len) {
    if (!tree || !key) return NULL;

    eb_btree_cursor *cursor = eb_calloc(1, sizeof(eb_btree_cursor));
    if (!cursor) return NULL;

    cursor->tree = tree;
    cursor->forward = true;

    eb_page_id leaf_id = find_leaf(tree, key, key_len);
    if (leaf_id == EB_PAGE_INVALID) {
        cursor->valid = false;
        return cursor;
    }

    eb_page *leaf = eb_buffer_fetch_page(tree->pool, leaf_id, false);
    if (!leaf) {
        cursor->valid = false;
        return cursor;
    }

    uint16_t slot;
    leaf_search(tree, leaf, key, key_len, &slot);

    cursor->current_page = leaf_id;
    cursor->current_slot = slot;
    cursor->valid = slot < leaf->header.slot_count;

    eb_buffer_unpin_page(tree->pool, leaf_id, false);

    return cursor;
}

bool eb_btree_cursor_next(eb_btree_cursor *cursor) {
    if (!cursor || !cursor->valid) return false;

    cursor->current_slot++;

    eb_page *page = eb_buffer_fetch_page(cursor->tree->pool,
                                          cursor->current_page, false);
    if (!page) {
        cursor->valid = false;
        return false;
    }

    if (cursor->current_slot >= page->header.slot_count) {
        /* Move to next page */
        eb_page_id next = page->header.next_page;
        eb_buffer_unpin_page(cursor->tree->pool, cursor->current_page, false);

        if (next == EB_PAGE_INVALID) {
            cursor->valid = false;
            return false;
        }

        cursor->current_page = next;
        cursor->current_slot = 0;

        page = eb_buffer_fetch_page(cursor->tree->pool, next, false);
        if (!page || page->header.slot_count == 0) {
            if (page) eb_buffer_unpin_page(cursor->tree->pool, next, false);
            cursor->valid = false;
            return false;
        }
    }

    eb_buffer_unpin_page(cursor->tree->pool, cursor->current_page, false);
    cursor->valid = true;
    return true;
}

bool eb_btree_cursor_get(eb_btree_cursor *cursor, eb_btree_entry *entry) {
    if (!cursor || !cursor->valid || !entry) return false;

    eb_page *page = eb_buffer_fetch_page(cursor->tree->pool,
                                          cursor->current_page, false);
    if (!page) return false;

    eb_btree_leaf_entry *leaf_entry = get_leaf_entry(page, cursor->current_slot);
    if (!leaf_entry) {
        eb_buffer_unpin_page(cursor->tree->pool, cursor->current_page, false);
        return false;
    }

    entry->key = leaf_entry_key(leaf_entry);
    entry->key_len = leaf_entry->key_len;
    entry->value = leaf_entry_value(leaf_entry);
    entry->value_len = leaf_entry->value_len;

    eb_buffer_unpin_page(cursor->tree->pool, cursor->current_page, false);
    return true;
}

bool eb_btree_cursor_valid(eb_btree_cursor *cursor) {
    return cursor && cursor->valid;
}

void eb_btree_cursor_close(eb_btree_cursor *cursor) {
    if (cursor) {
        eb_free(cursor->end_key);
        eb_free(cursor->cached_key);
        eb_free(cursor->cached_value);
        eb_free(cursor);
    }
}

void eb_btree_get_stats(eb_btree *tree, eb_btree_stats *stats) {
    if (!tree || !stats) return;

    stats->key_count = atomic_load(&tree->key_count);
    stats->height = tree->height;
    stats->lookups = atomic_load(&tree->lookups);
    stats->inserts = atomic_load(&tree->inserts);
    stats->deletes = atomic_load(&tree->deletes);
    stats->splits = atomic_load(&tree->splits);
    stats->merges = atomic_load(&tree->merges);
}

void eb_btree_reset_stats(eb_btree *tree) {
    if (!tree) return;

    atomic_store(&tree->lookups, 0);
    atomic_store(&tree->inserts, 0);
    atomic_store(&tree->deletes, 0);
    atomic_store(&tree->splits, 0);
    atomic_store(&tree->merges, 0);
}

uint64_t eb_btree_count(eb_btree *tree) {
    return tree ? atomic_load(&tree->key_count) : 0;
}
