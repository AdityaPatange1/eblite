/*
 * EBLite - Log-Structured Merge Tree
 *
 * LSM-Tree implementation for data storage with:
 * - MemTable: In-memory sorted structure (skip list)
 * - SSTable: Sorted string tables on disk
 * - Leveled compaction (L0-L6)
 * - Bloom filters per SSTable
 * - Block cache for hot data
 */

#ifndef EBLITE_STORAGE_LSM_H
#define EBLITE_STORAGE_LSM_H

#include "page.h"
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_lsm eb_lsm;
typedef struct eb_lsm_iterator eb_lsm_iterator;
typedef struct eb_memtable eb_memtable;
typedef struct eb_sstable eb_sstable;

/* LSM configuration */
typedef struct eb_lsm_config {
    const char *data_dir;           /* Directory for SSTable files */
    size_t memtable_size;           /* MemTable size before flush (default: 64MB) */
    size_t block_size;              /* SSTable block size (default: 16KB) */
    int max_levels;                 /* Maximum levels (default: 7) */
    double level_size_ratio;        /* Size ratio between levels (default: 10) */
    size_t block_cache_size;        /* Block cache size (default: 64MB) */
    double bloom_fp_rate;           /* Bloom filter false positive rate */
    int write_buffer_count;         /* Number of write buffers */
    bool enable_compression;        /* Enable block compression */
    int compaction_threads;         /* Parallel compaction threads */
} eb_lsm_config;

/* Default configuration values */
#define EB_LSM_DEFAULT_MEMTABLE_SIZE    (64 * 1024 * 1024)   /* 64MB */
#define EB_LSM_DEFAULT_BLOCK_SIZE       16384                /* 16KB */
#define EB_LSM_DEFAULT_MAX_LEVELS       7
#define EB_LSM_DEFAULT_SIZE_RATIO       10.0
#define EB_LSM_DEFAULT_CACHE_SIZE       (64 * 1024 * 1024)   /* 64MB */
#define EB_LSM_DEFAULT_BLOOM_FP         0.01                 /* 1% */

/* Key-value entry */
typedef struct eb_lsm_entry {
    const void *key;
    size_t key_len;
    const void *value;
    size_t value_len;
    uint64_t sequence;          /* Sequence number for MVCC */
    bool is_delete;             /* Tombstone marker */
} eb_lsm_entry;

/* LSM statistics */
typedef struct eb_lsm_stats {
    /* MemTable stats */
    size_t memtable_size;
    size_t memtable_count;
    size_t immutable_count;

    /* SSTable stats */
    int level_count;
    struct {
        int file_count;
        uint64_t total_size;
        uint64_t total_keys;
    } levels[8];

    /* Operation stats */
    uint64_t writes;
    uint64_t reads;
    uint64_t deletes;
    uint64_t compactions;
    uint64_t bytes_written;
    uint64_t bytes_read;

    /* Cache stats */
    uint64_t cache_hits;
    uint64_t cache_misses;
    double cache_hit_ratio;

    /* Bloom filter stats */
    uint64_t bloom_useful;      /* Bloom filters that avoided I/O */
    uint64_t bloom_checked;     /* Total bloom filter checks */
} eb_lsm_stats;

/* ============================================================================
 * LSM Lifecycle
 * ============================================================================ */

/* Create new LSM store */
eb_lsm *eb_lsm_create(const eb_lsm_config *config);

/* Open existing LSM store */
eb_lsm *eb_lsm_open(const char *data_dir);

/* Close LSM store */
void eb_lsm_close(eb_lsm *lsm);

/* ============================================================================
 * Point Operations
 * ============================================================================ */

/* Get value for key */
int eb_lsm_get(eb_lsm *lsm, const void *key, size_t key_len,
               void **value_out, size_t *value_len_out);

/* Put key-value pair */
int eb_lsm_put(eb_lsm *lsm, const void *key, size_t key_len,
               const void *value, size_t value_len);

/* Delete key (write tombstone) */
int eb_lsm_delete(eb_lsm *lsm, const void *key, size_t key_len);

/* Check if key exists */
bool eb_lsm_contains(eb_lsm *lsm, const void *key, size_t key_len);

/* ============================================================================
 * Batch Operations
 * ============================================================================ */

/* Write batch for atomic writes */
typedef struct eb_lsm_batch eb_lsm_batch;

/* Create write batch */
eb_lsm_batch *eb_lsm_batch_create(void);

/* Add put to batch */
int eb_lsm_batch_put(eb_lsm_batch *batch,
                     const void *key, size_t key_len,
                     const void *value, size_t value_len);

/* Add delete to batch */
int eb_lsm_batch_delete(eb_lsm_batch *batch,
                        const void *key, size_t key_len);

/* Clear batch */
void eb_lsm_batch_clear(eb_lsm_batch *batch);

/* Write batch atomically */
int eb_lsm_write(eb_lsm *lsm, eb_lsm_batch *batch);

/* Destroy batch */
void eb_lsm_batch_destroy(eb_lsm_batch *batch);

/* ============================================================================
 * Range Operations
 * ============================================================================ */

/* Create iterator for all entries */
eb_lsm_iterator *eb_lsm_iterator_create(eb_lsm *lsm);

/* Create iterator starting at key */
eb_lsm_iterator *eb_lsm_iterator_seek(eb_lsm *lsm,
                                       const void *key, size_t key_len);

/* Create iterator for range [start, end) */
eb_lsm_iterator *eb_lsm_iterator_range(eb_lsm *lsm,
                                        const void *start_key, size_t start_len,
                                        const void *end_key, size_t end_len);

/* Move to next entry */
bool eb_lsm_iterator_next(eb_lsm_iterator *iter);

/* Move to previous entry */
bool eb_lsm_iterator_prev(eb_lsm_iterator *iter);

/* Get current entry */
bool eb_lsm_iterator_get(eb_lsm_iterator *iter, eb_lsm_entry *entry);

/* Check if iterator is valid */
bool eb_lsm_iterator_valid(eb_lsm_iterator *iter);

/* Seek to first entry */
void eb_lsm_iterator_seek_first(eb_lsm_iterator *iter);

/* Seek to last entry */
void eb_lsm_iterator_seek_last(eb_lsm_iterator *iter);

/* Close iterator */
void eb_lsm_iterator_close(eb_lsm_iterator *iter);

/* ============================================================================
 * Compaction
 * ============================================================================ */

/* Trigger manual compaction */
int eb_lsm_compact(eb_lsm *lsm);

/* Compact specific level */
int eb_lsm_compact_level(eb_lsm *lsm, int level);

/* Set compaction priority */
void eb_lsm_set_compaction_priority(eb_lsm *lsm, int level, int priority);

/* Pause/resume background compaction */
void eb_lsm_pause_compaction(eb_lsm *lsm);
void eb_lsm_resume_compaction(eb_lsm *lsm);

/* Wait for all compactions to complete */
void eb_lsm_wait_compaction(eb_lsm *lsm);

/* ============================================================================
 * Snapshots
 * ============================================================================ */

typedef struct eb_lsm_snapshot eb_lsm_snapshot;

/* Create snapshot for consistent reads */
eb_lsm_snapshot *eb_lsm_snapshot_create(eb_lsm *lsm);

/* Read with snapshot */
int eb_lsm_get_snapshot(eb_lsm *lsm, eb_lsm_snapshot *snapshot,
                        const void *key, size_t key_len,
                        void **value_out, size_t *value_len_out);

/* Create iterator with snapshot */
eb_lsm_iterator *eb_lsm_iterator_snapshot(eb_lsm *lsm,
                                           eb_lsm_snapshot *snapshot);

/* Release snapshot */
void eb_lsm_snapshot_release(eb_lsm_snapshot *snapshot);

/* ============================================================================
 * Utilities
 * ============================================================================ */

/* Get statistics */
void eb_lsm_get_stats(eb_lsm *lsm, eb_lsm_stats *stats);

/* Reset statistics */
void eb_lsm_reset_stats(eb_lsm *lsm);

/* Flush MemTable to disk */
int eb_lsm_flush(eb_lsm *lsm);

/* Get approximate size of key range */
uint64_t eb_lsm_approximate_size(eb_lsm *lsm,
                                  const void *start_key, size_t start_len,
                                  const void *end_key, size_t end_len);

/* Get total entry count */
uint64_t eb_lsm_count(eb_lsm *lsm);

/* Verify data integrity */
int eb_lsm_verify(eb_lsm *lsm);

/* ============================================================================
 * MemTable API (Internal, but exposed for testing)
 * ============================================================================ */

/* Create MemTable */
eb_memtable *eb_memtable_create(size_t max_size);

/* Destroy MemTable */
void eb_memtable_destroy(eb_memtable *mem);

/* Insert into MemTable */
int eb_memtable_insert(eb_memtable *mem, const void *key, size_t key_len,
                       const void *value, size_t value_len, uint64_t seq);

/* Get from MemTable */
int eb_memtable_get(eb_memtable *mem, const void *key, size_t key_len,
                    void **value_out, size_t *value_len_out);

/* Get MemTable size */
size_t eb_memtable_size(eb_memtable *mem);

/* Check if MemTable is full */
bool eb_memtable_is_full(eb_memtable *mem);

/* ============================================================================
 * SSTable API (Internal, but exposed for testing)
 * ============================================================================ */

/* SSTable builder for creating new SSTables */
typedef struct eb_sstable_builder eb_sstable_builder;

/* Create SSTable builder */
eb_sstable_builder *eb_sstable_builder_create(const char *path, size_t block_size);

/* Add entry (must be in sorted order) */
int eb_sstable_builder_add(eb_sstable_builder *builder,
                           const void *key, size_t key_len,
                           const void *value, size_t value_len);

/* Finish building and return SSTable */
eb_sstable *eb_sstable_builder_finish(eb_sstable_builder *builder);

/* Cancel building */
void eb_sstable_builder_cancel(eb_sstable_builder *builder);

/* Open existing SSTable */
eb_sstable *eb_sstable_open(const char *path);

/* Close SSTable */
void eb_sstable_close(eb_sstable *sst);

/* Get from SSTable */
int eb_sstable_get(eb_sstable *sst, const void *key, size_t key_len,
                   void **value_out, size_t *value_len_out);

/* Create SSTable iterator */
eb_lsm_iterator *eb_sstable_iterator(eb_sstable *sst);

/* Get SSTable metadata */
uint64_t eb_sstable_size(eb_sstable *sst);
uint64_t eb_sstable_entry_count(eb_sstable *sst);
const void *eb_sstable_min_key(eb_sstable *sst, size_t *len);
const void *eb_sstable_max_key(eb_sstable *sst, size_t *len);

#endif /* EBLITE_STORAGE_LSM_H */
