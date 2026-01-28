/*
 * EBLite - Log-Structured Merge Tree Implementation
 */

#include "lsm.h"
#include "../core/memory.h"
#include "../core/error.h"
#include "../core/hash.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdatomic.h>

/* ============================================================================
 * Skip List Node (for MemTable)
 * ============================================================================ */

#define SKIPLIST_MAX_LEVEL 16

typedef struct skiplist_node {
    void *key;
    size_t key_len;
    void *value;
    size_t value_len;
    uint64_t sequence;
    bool is_delete;
    int level;
    struct skiplist_node *forward[];
} skiplist_node;

/* ============================================================================
 * MemTable Structure
 * ============================================================================ */

struct eb_memtable {
    skiplist_node *head;
    int level;
    size_t size;
    size_t max_size;
    size_t count;
    pthread_rwlock_t lock;
    atomic_uint_fast64_t refs;
};

/* ============================================================================
 * SSTable Structures
 * ============================================================================ */

/* SSTable file format:
 * [Data Blocks][Index Block][Bloom Filter][Footer]
 *
 * Data Block:
 * [Entry0][Entry1]...[EntryN][Restart Points][Num Restarts]
 *
 * Entry: [shared_len:varint][unshared_len:varint][value_len:varint]
 *        [key_delta][value]
 */

#define SSTABLE_MAGIC       0x53535442  /* "SSTB" */
#define SSTABLE_VERSION     1
#define SSTABLE_FOOTER_SIZE 48

typedef struct sstable_footer {
    uint32_t magic;
    uint32_t version;
    uint64_t index_offset;
    uint64_t index_size;
    uint64_t bloom_offset;
    uint64_t bloom_size;
    uint64_t data_size;
    uint64_t entry_count;
} sstable_footer;

typedef struct sstable_block_handle {
    uint64_t offset;
    uint64_t size;
} sstable_block_handle;

struct eb_sstable {
    char *path;
    int fd;
    size_t file_size;
    uint64_t entry_count;

    /* Cached index */
    uint8_t *index_data;
    size_t index_size;

    /* Bloom filter */
    eb_bloom *bloom;

    /* Key range */
    void *min_key;
    size_t min_key_len;
    void *max_key;
    size_t max_key_len;

    /* Block cache reference */
    atomic_uint_fast32_t refs;
};

struct eb_sstable_builder {
    char *path;
    int fd;
    size_t block_size;

    /* Current data block */
    uint8_t *block_buf;
    size_t block_offset;

    /* Index entries */
    struct {
        void *key;
        size_t key_len;
        uint64_t offset;
        uint64_t size;
    } *index_entries;
    size_t index_count;
    size_t index_capacity;

    /* Bloom filter */
    eb_bloom *bloom;

    /* Statistics */
    uint64_t data_size;
    uint64_t entry_count;

    /* Last key for prefix compression */
    void *last_key;
    size_t last_key_len;
};

/* ============================================================================
 * LSM Structure
 * ============================================================================ */

#define MAX_MEMTABLES 4
#define MAX_SSTABLES_PER_LEVEL 10

struct eb_lsm {
    eb_lsm_config config;
    char *data_dir;

    /* Active MemTable */
    eb_memtable *active_mem;

    /* Immutable MemTables (being flushed) */
    eb_memtable *immutable_mems[MAX_MEMTABLES];
    int immutable_count;

    /* SSTables organized by level */
    struct {
        eb_sstable *files[MAX_SSTABLES_PER_LEVEL * 10];
        int file_count;
        uint64_t total_size;
    } levels[8];

    /* Sequence number */
    atomic_uint_fast64_t sequence;

    /* Next file number */
    atomic_uint_fast64_t next_file_num;

    /* Statistics */
    atomic_uint_fast64_t writes;
    atomic_uint_fast64_t reads;
    atomic_uint_fast64_t deletes;
    atomic_uint_fast64_t compactions;
    atomic_uint_fast64_t bytes_written;
    atomic_uint_fast64_t bytes_read;
    atomic_uint_fast64_t cache_hits;
    atomic_uint_fast64_t cache_misses;
    atomic_uint_fast64_t bloom_useful;
    atomic_uint_fast64_t bloom_checked;

    /* Compaction state */
    pthread_t compaction_thread;
    bool compaction_running;
    bool compaction_paused;
    pthread_mutex_t compaction_lock;
    pthread_cond_t compaction_cond;

    /* Global lock */
    pthread_rwlock_t lock;
};

/* ============================================================================
 * Write Batch
 * ============================================================================ */

typedef struct batch_entry {
    void *key;
    size_t key_len;
    void *value;
    size_t value_len;
    bool is_delete;
} batch_entry;

struct eb_lsm_batch {
    batch_entry *entries;
    size_t count;
    size_t capacity;
};

/* ============================================================================
 * Iterator
 * ============================================================================ */

typedef struct iter_source {
    enum { ITER_MEMTABLE, ITER_SSTABLE } type;
    union {
        struct {
            eb_memtable *mem;
            skiplist_node *current;
        } mem;
        struct {
            eb_sstable *sst;
            uint64_t block_offset;
            uint64_t entry_offset;
        } sst;
    } u;
    eb_lsm_entry current_entry;
    bool valid;
} iter_source;

struct eb_lsm_iterator {
    eb_lsm *lsm;
    iter_source *sources;
    int source_count;
    int current_source;
    bool forward;
    void *end_key;
    size_t end_key_len;
    bool has_end;
    eb_lsm_snapshot *snapshot;
};

/* ============================================================================
 * Snapshot
 * ============================================================================ */

struct eb_lsm_snapshot {
    eb_lsm *lsm;
    uint64_t sequence;
    atomic_uint_fast32_t refs;
};

/* ============================================================================
 * Skip List Implementation
 * ============================================================================ */

static int random_level(void) {
    int level = 1;
    while (level < SKIPLIST_MAX_LEVEL && (rand() & 1)) {
        level++;
    }
    return level;
}

static skiplist_node *skiplist_node_create(int level, const void *key, size_t key_len,
                                            const void *value, size_t value_len,
                                            uint64_t seq, bool is_delete) {
    skiplist_node *node = eb_malloc(sizeof(skiplist_node) +
                                     level * sizeof(skiplist_node *));
    if (!node) return NULL;

    node->key = eb_memdup(key, key_len);
    node->key_len = key_len;
    node->value = value ? eb_memdup(value, value_len) : NULL;
    node->value_len = value_len;
    node->sequence = seq;
    node->is_delete = is_delete;
    node->level = level;

    for (int i = 0; i < level; i++) {
        node->forward[i] = NULL;
    }

    return node;
}

static void skiplist_node_destroy(skiplist_node *node) {
    if (node) {
        eb_free(node->key);
        eb_free(node->value);
        eb_free(node);
    }
}

static int key_compare(const void *a, size_t a_len,
                       const void *b, size_t b_len) {
    size_t min_len = a_len < b_len ? a_len : b_len;
    int cmp = memcmp(a, b, min_len);
    if (cmp != 0) return cmp;
    if (a_len < b_len) return -1;
    if (a_len > b_len) return 1;
    return 0;
}

/* ============================================================================
 * MemTable Implementation
 * ============================================================================ */

eb_memtable *eb_memtable_create(size_t max_size) {
    eb_memtable *mem = eb_calloc(1, sizeof(eb_memtable));
    if (!mem) return NULL;

    mem->head = skiplist_node_create(SKIPLIST_MAX_LEVEL, "", 0, NULL, 0, 0, false);
    if (!mem->head) {
        eb_free(mem);
        return NULL;
    }

    mem->level = 1;
    mem->max_size = max_size;
    pthread_rwlock_init(&mem->lock, NULL);
    atomic_store(&mem->refs, 1);

    return mem;
}

void eb_memtable_destroy(eb_memtable *mem) {
    if (!mem) return;

    skiplist_node *node = mem->head;
    while (node) {
        skiplist_node *next = node->forward[0];
        skiplist_node_destroy(node);
        node = next;
    }

    pthread_rwlock_destroy(&mem->lock);
    eb_free(mem);
}

int eb_memtable_insert(eb_memtable *mem, const void *key, size_t key_len,
                       const void *value, size_t value_len, uint64_t seq) {
    pthread_rwlock_wrlock(&mem->lock);

    skiplist_node *update[SKIPLIST_MAX_LEVEL];
    skiplist_node *x = mem->head;

    for (int i = mem->level - 1; i >= 0; i--) {
        while (x->forward[i] &&
               key_compare(x->forward[i]->key, x->forward[i]->key_len,
                           key, key_len) < 0) {
            x = x->forward[i];
        }
        update[i] = x;
    }

    x = x->forward[0];

    /* Check for existing key */
    if (x && key_compare(x->key, x->key_len, key, key_len) == 0) {
        /* Update existing entry */
        eb_free(x->value);
        x->value = value ? eb_memdup(value, value_len) : NULL;
        x->value_len = value_len;
        x->sequence = seq;
        x->is_delete = (value == NULL);
        pthread_rwlock_unlock(&mem->lock);
        return EB_OK;
    }

    /* Insert new entry */
    int level = random_level();
    if (level > mem->level) {
        for (int i = mem->level; i < level; i++) {
            update[i] = mem->head;
        }
        mem->level = level;
    }

    skiplist_node *node = skiplist_node_create(level, key, key_len,
                                                value, value_len, seq,
                                                value == NULL);
    if (!node) {
        pthread_rwlock_unlock(&mem->lock);
        return EB_ERROR(EB_NOMEM, "Cannot create node");
    }

    for (int i = 0; i < level; i++) {
        node->forward[i] = update[i]->forward[i];
        update[i]->forward[i] = node;
    }

    mem->size += sizeof(skiplist_node) + key_len + value_len;
    mem->count++;

    pthread_rwlock_unlock(&mem->lock);
    return EB_OK;
}

int eb_memtable_get(eb_memtable *mem, const void *key, size_t key_len,
                    void **value_out, size_t *value_len_out) {
    pthread_rwlock_rdlock(&mem->lock);

    skiplist_node *x = mem->head;

    for (int i = mem->level - 1; i >= 0; i--) {
        while (x->forward[i] &&
               key_compare(x->forward[i]->key, x->forward[i]->key_len,
                           key, key_len) < 0) {
            x = x->forward[i];
        }
    }

    x = x->forward[0];

    if (x && key_compare(x->key, x->key_len, key, key_len) == 0) {
        if (x->is_delete) {
            pthread_rwlock_unlock(&mem->lock);
            return EB_NOTFOUND;
        }

        if (value_out && x->value) {
            *value_out = eb_memdup(x->value, x->value_len);
            if (value_len_out) *value_len_out = x->value_len;
        }
        pthread_rwlock_unlock(&mem->lock);
        return EB_OK;
    }

    pthread_rwlock_unlock(&mem->lock);
    return EB_NOTFOUND;
}

size_t eb_memtable_size(eb_memtable *mem) {
    return mem ? mem->size : 0;
}

bool eb_memtable_is_full(eb_memtable *mem) {
    return mem && mem->size >= mem->max_size;
}

/* ============================================================================
 * SSTable Builder Implementation
 * ============================================================================ */

eb_sstable_builder *eb_sstable_builder_create(const char *path, size_t block_size) {
    eb_sstable_builder *builder = eb_calloc(1, sizeof(eb_sstable_builder));
    if (!builder) return NULL;

    builder->path = eb_strdup(path);
    builder->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (builder->fd < 0) {
        eb_free(builder->path);
        eb_free(builder);
        return NULL;
    }

    builder->block_size = block_size ? block_size : EB_LSM_DEFAULT_BLOCK_SIZE;
    builder->block_buf = eb_malloc(builder->block_size);
    builder->bloom = eb_bloom_create(100000, EB_LSM_DEFAULT_BLOOM_FP);

    builder->index_capacity = 64;
    builder->index_entries = eb_calloc(builder->index_capacity,
                                        sizeof(builder->index_entries[0]));

    return builder;
}

int eb_sstable_builder_add(eb_sstable_builder *builder,
                           const void *key, size_t key_len,
                           const void *value, size_t value_len) {
    if (!builder) return EB_ERROR(EB_ERROR, "Invalid builder");

    /* Add to bloom filter */
    eb_bloom_add(builder->bloom, key, key_len);

    /* Calculate entry size */
    size_t entry_size = 4 + key_len + 4 + value_len;  /* Simplified encoding */

    /* Check if block is full */
    if (builder->block_offset + entry_size > builder->block_size) {
        /* Flush current block */
        if (builder->block_offset > 0) {
            /* Write block to file */
            ssize_t written = write(builder->fd, builder->block_buf,
                                     builder->block_offset);
            if (written != (ssize_t)builder->block_offset) {
                return EB_ERROR(EB_IOERR, "Write failed");
            }

            /* Add index entry */
            if (builder->index_count >= builder->index_capacity) {
                builder->index_capacity *= 2;
                builder->index_entries = eb_realloc(builder->index_entries,
                    builder->index_capacity * sizeof(builder->index_entries[0]));
            }

            builder->index_entries[builder->index_count].key =
                eb_memdup(builder->last_key, builder->last_key_len);
            builder->index_entries[builder->index_count].key_len =
                builder->last_key_len;
            builder->index_entries[builder->index_count].offset =
                builder->data_size;
            builder->index_entries[builder->index_count].size =
                builder->block_offset;
            builder->index_count++;

            builder->data_size += builder->block_offset;
            builder->block_offset = 0;
        }
    }

    /* Write entry to block buffer */
    uint8_t *p = builder->block_buf + builder->block_offset;

    /* Key length */
    memcpy(p, &key_len, 4); p += 4;
    /* Key */
    memcpy(p, key, key_len); p += key_len;
    /* Value length */
    memcpy(p, &value_len, 4); p += 4;
    /* Value */
    memcpy(p, value, value_len); p += value_len;

    builder->block_offset = p - builder->block_buf;
    builder->entry_count++;

    /* Update last key */
    eb_free(builder->last_key);
    builder->last_key = eb_memdup(key, key_len);
    builder->last_key_len = key_len;

    return EB_OK;
}

eb_sstable *eb_sstable_builder_finish(eb_sstable_builder *builder) {
    if (!builder) return NULL;

    /* Flush remaining data block */
    if (builder->block_offset > 0) {
        write(builder->fd, builder->block_buf, builder->block_offset);

        /* Add final index entry */
        if (builder->index_count >= builder->index_capacity) {
            builder->index_capacity *= 2;
            builder->index_entries = eb_realloc(builder->index_entries,
                builder->index_capacity * sizeof(builder->index_entries[0]));
        }

        builder->index_entries[builder->index_count].key =
            eb_memdup(builder->last_key, builder->last_key_len);
        builder->index_entries[builder->index_count].key_len =
            builder->last_key_len;
        builder->index_entries[builder->index_count].offset =
            builder->data_size;
        builder->index_entries[builder->index_count].size =
            builder->block_offset;
        builder->index_count++;

        builder->data_size += builder->block_offset;
    }

    /* Write index block */
    uint64_t index_offset = builder->data_size;
    for (size_t i = 0; i < builder->index_count; i++) {
        uint32_t klen = builder->index_entries[i].key_len;
        write(builder->fd, &klen, 4);
        write(builder->fd, builder->index_entries[i].key, klen);
        write(builder->fd, &builder->index_entries[i].offset, 8);
        write(builder->fd, &builder->index_entries[i].size, 8);
    }
    uint64_t index_size = lseek(builder->fd, 0, SEEK_CUR) - index_offset;

    /* Write bloom filter */
    uint64_t bloom_offset = lseek(builder->fd, 0, SEEK_CUR);
    size_t bloom_size = eb_bloom_serialize(builder->bloom, NULL, 0);
    uint8_t *bloom_data = eb_malloc(bloom_size);
    eb_bloom_serialize(builder->bloom, bloom_data, bloom_size);
    write(builder->fd, bloom_data, bloom_size);
    eb_free(bloom_data);

    /* Write footer */
    sstable_footer footer = {
        .magic = SSTABLE_MAGIC,
        .version = SSTABLE_VERSION,
        .index_offset = index_offset,
        .index_size = index_size,
        .bloom_offset = bloom_offset,
        .bloom_size = bloom_size,
        .data_size = builder->data_size,
        .entry_count = builder->entry_count
    };
    write(builder->fd, &footer, sizeof(footer));

    fsync(builder->fd);
    close(builder->fd);
    builder->fd = -1;

    /* Open as SSTable */
    eb_sstable *sst = eb_sstable_open(builder->path);

    /* Cleanup builder */
    eb_sstable_builder_cancel(builder);

    return sst;
}

void eb_sstable_builder_cancel(eb_sstable_builder *builder) {
    if (!builder) return;

    if (builder->fd >= 0) {
        close(builder->fd);
        unlink(builder->path);
    }

    eb_free(builder->path);
    eb_free(builder->block_buf);
    eb_free(builder->last_key);
    eb_bloom_destroy(builder->bloom);

    for (size_t i = 0; i < builder->index_count; i++) {
        eb_free(builder->index_entries[i].key);
    }
    eb_free(builder->index_entries);

    eb_free(builder);
}

/* ============================================================================
 * SSTable Implementation
 * ============================================================================ */

eb_sstable *eb_sstable_open(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return NULL;
    }

    /* Read footer */
    sstable_footer footer;
    if (pread(fd, &footer, sizeof(footer), st.st_size - sizeof(footer))
            != sizeof(footer)) {
        close(fd);
        return NULL;
    }

    if (footer.magic != SSTABLE_MAGIC) {
        close(fd);
        return NULL;
    }

    eb_sstable *sst = eb_calloc(1, sizeof(eb_sstable));
    if (!sst) {
        close(fd);
        return NULL;
    }

    sst->path = eb_strdup(path);
    sst->fd = fd;
    sst->file_size = st.st_size;
    sst->entry_count = footer.entry_count;

    /* Load index */
    sst->index_size = footer.index_size;
    sst->index_data = eb_malloc(sst->index_size);
    pread(fd, sst->index_data, sst->index_size, footer.index_offset);

    /* Load bloom filter */
    uint8_t *bloom_data = eb_malloc(footer.bloom_size);
    pread(fd, bloom_data, footer.bloom_size, footer.bloom_offset);
    sst->bloom = eb_bloom_deserialize(bloom_data, footer.bloom_size);
    eb_free(bloom_data);

    atomic_store(&sst->refs, 1);

    return sst;
}

void eb_sstable_close(eb_sstable *sst) {
    if (!sst) return;

    if (atomic_fetch_sub(&sst->refs, 1) == 1) {
        if (sst->fd >= 0) close(sst->fd);
        eb_free(sst->path);
        eb_free(sst->index_data);
        eb_bloom_destroy(sst->bloom);
        eb_free(sst->min_key);
        eb_free(sst->max_key);
        eb_free(sst);
    }
}

int eb_sstable_get(eb_sstable *sst, const void *key, size_t key_len,
                   void **value_out, size_t *value_len_out) {
    if (!sst) return EB_NOTFOUND;

    /* Check bloom filter first */
    if (sst->bloom && !eb_bloom_may_contain(sst->bloom, key, key_len)) {
        return EB_NOTFOUND;
    }

    /* Binary search in index to find block */
    /* TODO: Implement proper block search */

    /* Read and search block */
    /* TODO: Implement block reading and searching */

    return EB_NOTFOUND;
}

uint64_t eb_sstable_size(eb_sstable *sst) {
    return sst ? sst->file_size : 0;
}

uint64_t eb_sstable_entry_count(eb_sstable *sst) {
    return sst ? sst->entry_count : 0;
}

/* ============================================================================
 * LSM Implementation
 * ============================================================================ */

eb_lsm *eb_lsm_create(const eb_lsm_config *config) {
    if (!config || !config->data_dir) {
        EB_ERROR(EB_ERROR, "Invalid configuration");
        return NULL;
    }

    mkdir(config->data_dir, 0755);

    eb_lsm *lsm = eb_calloc(1, sizeof(eb_lsm));
    if (!lsm) {
        EB_ERROR_OOM();
        return NULL;
    }

    lsm->config = *config;
    lsm->data_dir = eb_strdup(config->data_dir);

    /* Set defaults */
    if (lsm->config.memtable_size == 0) {
        lsm->config.memtable_size = EB_LSM_DEFAULT_MEMTABLE_SIZE;
    }
    if (lsm->config.block_size == 0) {
        lsm->config.block_size = EB_LSM_DEFAULT_BLOCK_SIZE;
    }
    if (lsm->config.max_levels == 0) {
        lsm->config.max_levels = EB_LSM_DEFAULT_MAX_LEVELS;
    }

    /* Create active MemTable */
    lsm->active_mem = eb_memtable_create(lsm->config.memtable_size);
    if (!lsm->active_mem) {
        eb_free(lsm->data_dir);
        eb_free(lsm);
        return NULL;
    }

    atomic_store(&lsm->sequence, 1);
    atomic_store(&lsm->next_file_num, 1);

    pthread_rwlock_init(&lsm->lock, NULL);
    pthread_mutex_init(&lsm->compaction_lock, NULL);
    pthread_cond_init(&lsm->compaction_cond, NULL);

    return lsm;
}

eb_lsm *eb_lsm_open(const char *data_dir) {
    eb_lsm_config config = {
        .data_dir = data_dir,
    };

    eb_lsm *lsm = eb_lsm_create(&config);
    if (!lsm) return NULL;

    /* Scan for existing SSTable files */
    DIR *dir = opendir(data_dir);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strstr(ent->d_name, ".sst")) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", data_dir, ent->d_name);

                eb_sstable *sst = eb_sstable_open(path);
                if (sst) {
                    /* Add to level 0 for now */
                    /* TODO: Parse level from filename */
                    int level = 0;
                    if (lsm->levels[level].file_count < MAX_SSTABLES_PER_LEVEL * 10) {
                        lsm->levels[level].files[lsm->levels[level].file_count++] = sst;
                        lsm->levels[level].total_size += eb_sstable_size(sst);
                    } else {
                        eb_sstable_close(sst);
                    }
                }
            }
        }
        closedir(dir);
    }

    return lsm;
}

void eb_lsm_close(eb_lsm *lsm) {
    if (!lsm) return;

    /* Stop compaction */
    if (lsm->compaction_running) {
        lsm->compaction_running = false;
        pthread_cond_signal(&lsm->compaction_cond);
        pthread_join(lsm->compaction_thread, NULL);
    }

    /* Flush MemTable */
    eb_lsm_flush(lsm);

    /* Destroy MemTables */
    eb_memtable_destroy(lsm->active_mem);
    for (int i = 0; i < lsm->immutable_count; i++) {
        eb_memtable_destroy(lsm->immutable_mems[i]);
    }

    /* Close SSTables */
    for (int l = 0; l < 8; l++) {
        for (int i = 0; i < lsm->levels[l].file_count; i++) {
            eb_sstable_close(lsm->levels[l].files[i]);
        }
    }

    pthread_rwlock_destroy(&lsm->lock);
    pthread_mutex_destroy(&lsm->compaction_lock);
    pthread_cond_destroy(&lsm->compaction_cond);

    eb_free(lsm->data_dir);
    eb_free(lsm);
}

int eb_lsm_put(eb_lsm *lsm, const void *key, size_t key_len,
               const void *value, size_t value_len) {
    if (!lsm || !key) return EB_ERROR(EB_ERROR, "Invalid arguments");

    pthread_rwlock_wrlock(&lsm->lock);

    uint64_t seq = atomic_fetch_add(&lsm->sequence, 1);

    int err = eb_memtable_insert(lsm->active_mem, key, key_len,
                                  value, value_len, seq);
    if (err != EB_OK) {
        pthread_rwlock_unlock(&lsm->lock);
        return err;
    }

    atomic_fetch_add(&lsm->writes, 1);
    atomic_fetch_add(&lsm->bytes_written, key_len + value_len);

    /* Check if MemTable is full */
    if (eb_memtable_is_full(lsm->active_mem)) {
        /* Make immutable and create new active */
        if (lsm->immutable_count < MAX_MEMTABLES) {
            lsm->immutable_mems[lsm->immutable_count++] = lsm->active_mem;
            lsm->active_mem = eb_memtable_create(lsm->config.memtable_size);

            /* Signal compaction */
            pthread_cond_signal(&lsm->compaction_cond);
        }
    }

    pthread_rwlock_unlock(&lsm->lock);
    return EB_OK;
}

int eb_lsm_get(eb_lsm *lsm, const void *key, size_t key_len,
               void **value_out, size_t *value_len_out) {
    if (!lsm || !key) return EB_ERROR(EB_ERROR, "Invalid arguments");

    pthread_rwlock_rdlock(&lsm->lock);
    atomic_fetch_add(&lsm->reads, 1);

    /* Check active MemTable */
    int err = eb_memtable_get(lsm->active_mem, key, key_len,
                               value_out, value_len_out);
    if (err == EB_OK) {
        atomic_fetch_add(&lsm->cache_hits, 1);
        pthread_rwlock_unlock(&lsm->lock);
        return EB_OK;
    }

    /* Check immutable MemTables */
    for (int i = lsm->immutable_count - 1; i >= 0; i--) {
        err = eb_memtable_get(lsm->immutable_mems[i], key, key_len,
                               value_out, value_len_out);
        if (err == EB_OK) {
            atomic_fetch_add(&lsm->cache_hits, 1);
            pthread_rwlock_unlock(&lsm->lock);
            return EB_OK;
        }
    }

    /* Check SSTables (level by level) */
    for (int l = 0; l < 8; l++) {
        for (int i = lsm->levels[l].file_count - 1; i >= 0; i--) {
            atomic_fetch_add(&lsm->bloom_checked, 1);

            err = eb_sstable_get(lsm->levels[l].files[i], key, key_len,
                                  value_out, value_len_out);
            if (err == EB_OK) {
                atomic_fetch_add(&lsm->bytes_read, *value_len_out);
                pthread_rwlock_unlock(&lsm->lock);
                return EB_OK;
            }

            if (err == EB_NOTFOUND) {
                atomic_fetch_add(&lsm->bloom_useful, 1);
            }
        }
    }

    atomic_fetch_add(&lsm->cache_misses, 1);
    pthread_rwlock_unlock(&lsm->lock);
    return EB_NOTFOUND;
}

int eb_lsm_delete(eb_lsm *lsm, const void *key, size_t key_len) {
    if (!lsm || !key) return EB_ERROR(EB_ERROR, "Invalid arguments");

    pthread_rwlock_wrlock(&lsm->lock);

    uint64_t seq = atomic_fetch_add(&lsm->sequence, 1);

    /* Insert tombstone (NULL value) */
    int err = eb_memtable_insert(lsm->active_mem, key, key_len,
                                  NULL, 0, seq);

    atomic_fetch_add(&lsm->deletes, 1);

    pthread_rwlock_unlock(&lsm->lock);
    return err;
}

bool eb_lsm_contains(eb_lsm *lsm, const void *key, size_t key_len) {
    void *value = NULL;
    size_t value_len = 0;
    int err = eb_lsm_get(lsm, key, key_len, &value, &value_len);
    eb_free(value);
    return err == EB_OK;
}

int eb_lsm_flush(eb_lsm *lsm) {
    if (!lsm) return EB_ERROR(EB_ERROR, "Invalid LSM");

    pthread_rwlock_wrlock(&lsm->lock);

    /* Make current MemTable immutable */
    if (lsm->active_mem && eb_memtable_size(lsm->active_mem) > 0) {
        if (lsm->immutable_count < MAX_MEMTABLES) {
            lsm->immutable_mems[lsm->immutable_count++] = lsm->active_mem;
            lsm->active_mem = eb_memtable_create(lsm->config.memtable_size);
        }
    }

    /* Flush all immutable MemTables */
    while (lsm->immutable_count > 0) {
        eb_memtable *mem = lsm->immutable_mems[0];

        /* Create SSTable from MemTable */
        uint64_t file_num = atomic_fetch_add(&lsm->next_file_num, 1);
        char path[512];
        snprintf(path, sizeof(path), "%s/%08llu_0.sst",
                 lsm->data_dir, (unsigned long long)file_num);

        eb_sstable_builder *builder =
            eb_sstable_builder_create(path, lsm->config.block_size);

        if (builder) {
            /* Iterate through MemTable and add to SSTable */
            skiplist_node *node = mem->head->forward[0];
            while (node) {
                if (!node->is_delete) {
                    eb_sstable_builder_add(builder,
                                            node->key, node->key_len,
                                            node->value, node->value_len);
                }
                node = node->forward[0];
            }

            eb_sstable *sst = eb_sstable_builder_finish(builder);
            if (sst && lsm->levels[0].file_count < MAX_SSTABLES_PER_LEVEL * 10) {
                lsm->levels[0].files[lsm->levels[0].file_count++] = sst;
                lsm->levels[0].total_size += eb_sstable_size(sst);
            } else if (sst) {
                eb_sstable_close(sst);
            }
        }

        /* Remove from immutable list */
        eb_memtable_destroy(mem);
        for (int i = 0; i < lsm->immutable_count - 1; i++) {
            lsm->immutable_mems[i] = lsm->immutable_mems[i + 1];
        }
        lsm->immutable_count--;

        atomic_fetch_add(&lsm->compactions, 1);
    }

    pthread_rwlock_unlock(&lsm->lock);
    return EB_OK;
}

void eb_lsm_get_stats(eb_lsm *lsm, eb_lsm_stats *stats) {
    if (!lsm || !stats) return;

    memset(stats, 0, sizeof(eb_lsm_stats));

    pthread_rwlock_rdlock(&lsm->lock);

    stats->memtable_size = eb_memtable_size(lsm->active_mem);
    stats->memtable_count = 1;
    stats->immutable_count = lsm->immutable_count;

    for (int l = 0; l < 8; l++) {
        stats->levels[l].file_count = lsm->levels[l].file_count;
        stats->levels[l].total_size = lsm->levels[l].total_size;
        for (int i = 0; i < lsm->levels[l].file_count; i++) {
            stats->levels[l].total_keys +=
                eb_sstable_entry_count(lsm->levels[l].files[i]);
        }
        if (lsm->levels[l].file_count > 0) {
            stats->level_count = l + 1;
        }
    }

    stats->writes = atomic_load(&lsm->writes);
    stats->reads = atomic_load(&lsm->reads);
    stats->deletes = atomic_load(&lsm->deletes);
    stats->compactions = atomic_load(&lsm->compactions);
    stats->bytes_written = atomic_load(&lsm->bytes_written);
    stats->bytes_read = atomic_load(&lsm->bytes_read);

    stats->cache_hits = atomic_load(&lsm->cache_hits);
    stats->cache_misses = atomic_load(&lsm->cache_misses);
    uint64_t total = stats->cache_hits + stats->cache_misses;
    stats->cache_hit_ratio = total > 0 ? (double)stats->cache_hits / total : 0.0;

    stats->bloom_useful = atomic_load(&lsm->bloom_useful);
    stats->bloom_checked = atomic_load(&lsm->bloom_checked);

    pthread_rwlock_unlock(&lsm->lock);
}

/* Write batch implementation */
eb_lsm_batch *eb_lsm_batch_create(void) {
    eb_lsm_batch *batch = eb_calloc(1, sizeof(eb_lsm_batch));
    if (!batch) return NULL;

    batch->capacity = 16;
    batch->entries = eb_calloc(batch->capacity, sizeof(batch_entry));

    return batch;
}

int eb_lsm_batch_put(eb_lsm_batch *batch,
                     const void *key, size_t key_len,
                     const void *value, size_t value_len) {
    if (!batch) return EB_ERROR(EB_ERROR, "Invalid batch");

    if (batch->count >= batch->capacity) {
        batch->capacity *= 2;
        batch->entries = eb_realloc(batch->entries,
                                     batch->capacity * sizeof(batch_entry));
    }

    batch_entry *e = &batch->entries[batch->count++];
    e->key = eb_memdup(key, key_len);
    e->key_len = key_len;
    e->value = eb_memdup(value, value_len);
    e->value_len = value_len;
    e->is_delete = false;

    return EB_OK;
}

int eb_lsm_batch_delete(eb_lsm_batch *batch,
                        const void *key, size_t key_len) {
    if (!batch) return EB_ERROR(EB_ERROR, "Invalid batch");

    if (batch->count >= batch->capacity) {
        batch->capacity *= 2;
        batch->entries = eb_realloc(batch->entries,
                                     batch->capacity * sizeof(batch_entry));
    }

    batch_entry *e = &batch->entries[batch->count++];
    e->key = eb_memdup(key, key_len);
    e->key_len = key_len;
    e->value = NULL;
    e->value_len = 0;
    e->is_delete = true;

    return EB_OK;
}

void eb_lsm_batch_clear(eb_lsm_batch *batch) {
    if (!batch) return;

    for (size_t i = 0; i < batch->count; i++) {
        eb_free(batch->entries[i].key);
        eb_free(batch->entries[i].value);
    }
    batch->count = 0;
}

int eb_lsm_write(eb_lsm *lsm, eb_lsm_batch *batch) {
    if (!lsm || !batch) return EB_ERROR(EB_ERROR, "Invalid arguments");

    pthread_rwlock_wrlock(&lsm->lock);

    for (size_t i = 0; i < batch->count; i++) {
        batch_entry *e = &batch->entries[i];
        uint64_t seq = atomic_fetch_add(&lsm->sequence, 1);

        eb_memtable_insert(lsm->active_mem, e->key, e->key_len,
                            e->is_delete ? NULL : e->value,
                            e->is_delete ? 0 : e->value_len, seq);
    }

    pthread_rwlock_unlock(&lsm->lock);
    return EB_OK;
}

void eb_lsm_batch_destroy(eb_lsm_batch *batch) {
    if (!batch) return;
    eb_lsm_batch_clear(batch);
    eb_free(batch->entries);
    eb_free(batch);
}
