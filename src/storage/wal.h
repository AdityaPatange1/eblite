/*
 * EBLite - Write-Ahead Log
 *
 * ARIES-style write-ahead logging for durability and recovery.
 * Features:
 * - Log records: UNDO, REDO, CLR, CHECKPOINT
 * - Group commit for batching
 * - Segmented log files with rotation
 * - Async flush with fsync guarantees
 */

#ifndef EBLITE_STORAGE_WAL_H
#define EBLITE_STORAGE_WAL_H

#include "page.h"
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_wal eb_wal;
typedef struct eb_wal_record eb_wal_record;
typedef struct eb_wal_iterator eb_wal_iterator;

/* WAL configuration */
typedef struct eb_wal_config {
    const char *wal_dir;        /* Directory for WAL files */
    size_t segment_size;        /* Size of each WAL segment */
    size_t buffer_size;         /* Write buffer size */
    bool sync_on_commit;        /* fsync after each commit */
    int group_commit_ms;        /* Group commit delay (0 = disabled) */
    int max_segments;           /* Maximum segments before rotation */
} eb_wal_config;

/* Default configuration */
#define EB_WAL_DEFAULT_SEGMENT_SIZE (64 * 1024 * 1024)  /* 64MB */
#define EB_WAL_DEFAULT_BUFFER_SIZE  (1024 * 1024)       /* 1MB */
#define EB_WAL_DEFAULT_MAX_SEGMENTS 16

/* Log record types */
typedef enum eb_wal_record_type {
    EB_WAL_BEGIN = 1,           /* Transaction begin */
    EB_WAL_COMMIT,              /* Transaction commit */
    EB_WAL_ABORT,               /* Transaction abort */
    EB_WAL_UPDATE,              /* Page update (REDO + UNDO) */
    EB_WAL_INSERT,              /* Record insert */
    EB_WAL_DELETE,              /* Record delete */
    EB_WAL_CLR,                 /* Compensation Log Record */
    EB_WAL_CHECKPOINT_BEGIN,    /* Checkpoint start */
    EB_WAL_CHECKPOINT_END,      /* Checkpoint end */
    EB_WAL_PAGE_ALLOC,          /* Page allocation */
    EB_WAL_PAGE_FREE,           /* Page deallocation */
} eb_wal_record_type;

/* Log record header (fixed size) */
typedef struct eb_wal_header {
    uint32_t length;            /* Total record length */
    uint32_t checksum;          /* CRC32C of record */
    eb_lsn lsn;                 /* Log sequence number */
    eb_lsn prev_lsn;            /* Previous LSN for this transaction */
    uint32_t txn_id;            /* Transaction ID */
    uint8_t type;               /* Record type */
    uint8_t flags;              /* Record flags */
    uint16_t reserved;          /* Padding */
} eb_wal_header;

/* Page update record */
typedef struct eb_wal_update {
    eb_wal_header header;
    eb_page_id page_id;         /* Page being modified */
    uint16_t offset;            /* Offset within page */
    uint16_t old_len;           /* Length of old data */
    uint16_t new_len;           /* Length of new data */
    uint16_t reserved;
    /* Followed by: old_data[old_len], new_data[new_len] */
} eb_wal_update;

/* CLR (Compensation Log Record) */
typedef struct eb_wal_clr {
    eb_wal_header header;
    eb_lsn undo_next_lsn;       /* Next LSN to undo */
    eb_page_id page_id;         /* Page being compensated */
    uint16_t offset;            /* Offset within page */
    uint16_t length;            /* Length of redo data */
    /* Followed by: redo_data[length] */
} eb_wal_clr;

/* Checkpoint record */
typedef struct eb_wal_checkpoint {
    eb_wal_header header;
    uint32_t active_txn_count;  /* Number of active transactions */
    uint32_t dirty_page_count;  /* Number of dirty pages */
    eb_lsn min_active_lsn;      /* Minimum LSN of active transactions */
    /* Followed by: txn_table, dirty_page_table */
} eb_wal_checkpoint;

/* Active transaction entry (for checkpoint) */
typedef struct eb_wal_txn_entry {
    uint32_t txn_id;
    eb_lsn last_lsn;
    uint8_t state;              /* 0=active, 1=committing, 2=aborting */
    uint8_t reserved[3];
} eb_wal_txn_entry;

/* Dirty page entry (for checkpoint) */
typedef struct eb_wal_dirty_entry {
    eb_page_id page_id;
    eb_lsn recovery_lsn;        /* First LSN that dirtied page */
} eb_wal_dirty_entry;

/* ============================================================================
 * WAL API
 * ============================================================================ */

/* Create WAL manager */
eb_wal *eb_wal_create(const eb_wal_config *config);

/* Create with default configuration */
eb_wal *eb_wal_create_default(const char *wal_dir);

/* Open existing WAL */
eb_wal *eb_wal_open(const char *wal_dir);

/* Close WAL (flush pending writes) */
void eb_wal_close(eb_wal *wal);

/* ============================================================================
 * Writing Log Records
 * ============================================================================ */

/* Begin transaction */
eb_lsn eb_wal_log_begin(eb_wal *wal, uint32_t txn_id);

/* Commit transaction */
eb_lsn eb_wal_log_commit(eb_wal *wal, uint32_t txn_id);

/* Abort transaction */
eb_lsn eb_wal_log_abort(eb_wal *wal, uint32_t txn_id);

/* Log page update */
eb_lsn eb_wal_log_update(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t offset,
                          const void *old_data, uint16_t old_len,
                          const void *new_data, uint16_t new_len);

/* Log insert */
eb_lsn eb_wal_log_insert(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t slot_idx, const void *data, uint16_t len);

/* Log delete */
eb_lsn eb_wal_log_delete(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t slot_idx, const void *data, uint16_t len);

/* Log CLR (during undo) */
eb_lsn eb_wal_log_clr(eb_wal *wal, uint32_t txn_id, eb_lsn undo_next_lsn,
                       eb_page_id page_id, uint16_t offset,
                       const void *data, uint16_t len);

/* Log page allocation */
eb_lsn eb_wal_log_page_alloc(eb_wal *wal, uint32_t txn_id, eb_page_id page_id);

/* Log page free */
eb_lsn eb_wal_log_page_free(eb_wal *wal, uint32_t txn_id, eb_page_id page_id);

/* ============================================================================
 * Checkpointing
 * ============================================================================ */

/* Begin checkpoint */
eb_lsn eb_wal_checkpoint_begin(eb_wal *wal);

/* End checkpoint */
eb_lsn eb_wal_checkpoint_end(eb_wal *wal,
                              const eb_wal_txn_entry *txns, uint32_t txn_count,
                              const eb_wal_dirty_entry *dirty, uint32_t dirty_count);

/* Get last checkpoint LSN */
eb_lsn eb_wal_last_checkpoint(eb_wal *wal);

/* ============================================================================
 * Flushing and Sync
 * ============================================================================ */

/* Flush buffer to disk (no fsync) */
int eb_wal_flush(eb_wal *wal);

/* Sync to disk (fsync) */
int eb_wal_sync(eb_wal *wal);

/* Flush up to LSN */
int eb_wal_flush_to_lsn(eb_wal *wal, eb_lsn lsn);

/* Get current flushed LSN */
eb_lsn eb_wal_flushed_lsn(eb_wal *wal);

/* ============================================================================
 * Reading Log Records (for recovery)
 * ============================================================================ */

/* Create iterator from LSN */
eb_wal_iterator *eb_wal_iterator_create(eb_wal *wal, eb_lsn start_lsn);

/* Create iterator for all records */
eb_wal_iterator *eb_wal_iterator_create_all(eb_wal *wal);

/* Get next record */
eb_wal_record *eb_wal_iterator_next(eb_wal_iterator *iter);

/* Destroy iterator */
void eb_wal_iterator_destroy(eb_wal_iterator *iter);

/* Access record data */
eb_wal_header *eb_wal_record_header(eb_wal_record *rec);
const void *eb_wal_record_data(eb_wal_record *rec);
size_t eb_wal_record_data_len(eb_wal_record *rec);

/* ============================================================================
 * WAL Maintenance
 * ============================================================================ */

/* Truncate WAL up to LSN (after checkpoint) */
int eb_wal_truncate(eb_wal *wal, eb_lsn lsn);

/* Get WAL size in bytes */
uint64_t eb_wal_size(eb_wal *wal);

/* Get segment count */
int eb_wal_segment_count(eb_wal *wal);

/* Archive old segments */
int eb_wal_archive(eb_wal *wal, const char *archive_dir);

/* WAL statistics */
typedef struct eb_wal_stats {
    eb_lsn current_lsn;
    eb_lsn flushed_lsn;
    eb_lsn checkpoint_lsn;
    uint64_t bytes_written;
    uint64_t records_written;
    uint64_t flushes;
    uint64_t syncs;
    int segment_count;
} eb_wal_stats;

void eb_wal_get_stats(eb_wal *wal, eb_wal_stats *stats);

#endif /* EBLITE_STORAGE_WAL_H */
