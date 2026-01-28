/*
 * EBLite - Transaction Manager
 *
 * ACID transaction support with:
 * - Two-Phase Locking (2PL) concurrency control
 * - ARIES-style Write-Ahead Logging
 * - Multiple isolation levels
 */

#ifndef EBLITE_TXN_H
#define EBLITE_TXN_H

#include "../storage/wal.h"
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_txn_mgr eb_txn_mgr;
typedef struct eb_txn eb_txn;
typedef struct eb_lock_mgr eb_lock_mgr;
typedef struct eb_savepoint eb_savepoint;

/* Transaction IDs */
typedef uint64_t eb_txn_id;
#define EB_TXN_INVALID  0

/* Transaction states */
typedef enum eb_txn_state {
    TXN_ACTIVE,         /* Transaction is active */
    TXN_PREPARING,      /* Preparing to commit (2PC) */
    TXN_PREPARED,       /* Prepared (2PC) */
    TXN_COMMITTING,     /* Commit in progress */
    TXN_COMMITTED,      /* Successfully committed */
    TXN_ABORTING,       /* Abort in progress */
    TXN_ABORTED,        /* Aborted/rolled back */
} eb_txn_state;

/* Isolation levels */
typedef enum eb_isolation {
    ISOLATION_READ_UNCOMMITTED,
    ISOLATION_READ_COMMITTED,
    ISOLATION_REPEATABLE_READ,
    ISOLATION_SERIALIZABLE,
} eb_isolation;

/* Lock modes */
typedef enum eb_lock_mode {
    LOCK_NONE = 0,
    LOCK_IS,            /* Intention shared */
    LOCK_IX,            /* Intention exclusive */
    LOCK_S,             /* Shared (read) */
    LOCK_SIX,           /* Shared + intention exclusive */
    LOCK_X,             /* Exclusive (write) */
} eb_lock_mode;

/* Lock granularity */
typedef enum eb_lock_granularity {
    LOCK_DATABASE,
    LOCK_TABLE,
    LOCK_PAGE,
    LOCK_ROW,
} eb_lock_granularity;

/* Lock resource identifier */
typedef struct eb_lock_resource {
    eb_lock_granularity granularity;
    uint32_t db_id;
    uint32_t table_id;
    uint32_t page_id;
    uint64_t row_id;
} eb_lock_resource;

/* Lock entry */
typedef struct eb_lock_entry {
    eb_lock_resource resource;
    eb_lock_mode mode;
    eb_txn_id txn_id;
    bool granted;
    struct eb_lock_entry *next;     /* Hash chain */
    struct eb_lock_entry *wait_next; /* Wait queue */
} eb_lock_entry;

/* Savepoint */
struct eb_savepoint {
    char name[64];
    uint64_t lsn;               /* LSN at savepoint */
    int lock_count;             /* Number of locks held */
    eb_savepoint *prev;
};

/* Transaction */
struct eb_txn {
    eb_txn_id id;
    eb_txn_state state;
    eb_isolation isolation;

    /* Timestamps */
    uint64_t start_time;
    uint64_t commit_time;
    uint64_t timeout;           /* Timeout in ms (0 = no timeout) */

    /* Logging */
    uint64_t first_lsn;         /* First log record */
    uint64_t last_lsn;          /* Last log record */
    uint64_t undo_next_lsn;     /* Next LSN for undo */

    /* Locks */
    eb_lock_entry *locks;       /* List of held locks */
    int lock_count;

    /* Savepoints */
    eb_savepoint *savepoints;
    int savepoint_count;

    /* Wait state */
    eb_txn_id wait_for;         /* Transaction we're waiting for */
    eb_lock_resource wait_resource;

    /* Statistics */
    uint64_t rows_read;
    uint64_t rows_written;
    uint64_t pages_accessed;

    /* Links */
    eb_txn *prev;
    eb_txn *next;
};

/* Lock manager */
struct eb_lock_mgr {
    /* Lock hash table */
    eb_lock_entry **hash_table;
    size_t hash_size;

    /* Wait-for graph */
    struct {
        eb_txn_id waiter;
        eb_txn_id holder;
    } *wait_graph;
    int wait_count;
    int wait_capacity;

    /* Configuration */
    bool enable_deadlock_detection;
    uint64_t lock_timeout_ms;
    uint64_t deadlock_check_interval;

    /* Statistics */
    uint64_t locks_acquired;
    uint64_t locks_released;
    uint64_t deadlocks_detected;
    uint64_t lock_waits;

    pthread_mutex_t mutex;
    pthread_cond_t cond;
};

/* Transaction manager */
struct eb_txn_mgr {
    /* Transaction table */
    eb_txn *active_list;
    eb_txn *free_list;
    int active_count;
    int max_transactions;

    /* ID generation */
    eb_txn_id next_id;

    /* Lock manager */
    eb_lock_mgr *lock_mgr;

    /* WAL */
    eb_wal *wal;

    /* Configuration */
    eb_isolation default_isolation;
    uint64_t default_timeout;

    /* Checkpointing */
    uint64_t last_checkpoint_lsn;
    uint64_t checkpoint_interval;

    /* Statistics */
    uint64_t txn_started;
    uint64_t txn_committed;
    uint64_t txn_aborted;

    pthread_mutex_t mutex;
    pthread_rwlock_t txn_table_lock;
};

/* ============================================================================
 * Transaction Manager API
 * ============================================================================ */

/* Create/destroy transaction manager */
eb_txn_mgr *eb_txn_mgr_create(eb_wal *wal, int max_transactions);
void eb_txn_mgr_destroy(eb_txn_mgr *mgr);

/* Configuration */
void eb_txn_mgr_set_default_isolation(eb_txn_mgr *mgr, eb_isolation level);
void eb_txn_mgr_set_default_timeout(eb_txn_mgr *mgr, uint64_t timeout_ms);
void eb_txn_mgr_enable_deadlock_detection(eb_txn_mgr *mgr, bool enable);

/* Transaction lifecycle */
eb_txn *eb_txn_begin(eb_txn_mgr *mgr);
eb_txn *eb_txn_begin_isolation(eb_txn_mgr *mgr, eb_isolation level);
int eb_txn_commit(eb_txn *txn);
int eb_txn_abort(eb_txn *txn);
int eb_txn_rollback(eb_txn *txn);  /* Alias for abort */

/* Savepoints */
int eb_txn_savepoint(eb_txn *txn, const char *name);
int eb_txn_rollback_to(eb_txn *txn, const char *name);
int eb_txn_release_savepoint(eb_txn *txn, const char *name);

/* Transaction state */
eb_txn_state eb_txn_get_state(eb_txn *txn);
eb_txn_id eb_txn_get_id(eb_txn *txn);
bool eb_txn_is_active(eb_txn *txn);

/* Transaction lookup */
eb_txn *eb_txn_mgr_find(eb_txn_mgr *mgr, eb_txn_id id);
int eb_txn_mgr_list_active(eb_txn_mgr *mgr, eb_txn_id *ids, int max_count);

/* ============================================================================
 * Lock Manager API
 * ============================================================================ */

/* Create/destroy lock manager */
eb_lock_mgr *eb_lock_mgr_create(size_t hash_size);
void eb_lock_mgr_destroy(eb_lock_mgr *mgr);

/* Lock operations */
int eb_lock_acquire(eb_txn *txn, eb_lock_resource *resource, eb_lock_mode mode);
int eb_lock_release(eb_txn *txn, eb_lock_resource *resource);
int eb_lock_release_all(eb_txn *txn);
int eb_lock_upgrade(eb_txn *txn, eb_lock_resource *resource, eb_lock_mode mode);

/* Lock queries */
eb_lock_mode eb_lock_get_mode(eb_txn *txn, eb_lock_resource *resource);
bool eb_lock_held(eb_txn *txn, eb_lock_resource *resource);
int eb_lock_count(eb_txn *txn);

/* Deadlock detection */
bool eb_lock_detect_deadlock(eb_lock_mgr *mgr);
eb_txn_id eb_lock_choose_victim(eb_lock_mgr *mgr);

/* Lock convenience functions */
int eb_lock_table_shared(eb_txn *txn, uint32_t table_id);
int eb_lock_table_exclusive(eb_txn *txn, uint32_t table_id);
int eb_lock_row_shared(eb_txn *txn, uint32_t table_id, uint64_t row_id);
int eb_lock_row_exclusive(eb_txn *txn, uint32_t table_id, uint64_t row_id);

/* ============================================================================
 * Recovery API
 * ============================================================================ */

/* Recovery phases */
int eb_recovery_analyze(eb_txn_mgr *mgr, eb_wal *wal,
                        uint64_t *redo_lsn, eb_txn_id **active_txns, int *count);
int eb_recovery_redo(eb_txn_mgr *mgr, eb_wal *wal, uint64_t start_lsn);
int eb_recovery_undo(eb_txn_mgr *mgr, eb_wal *wal,
                     eb_txn_id *txn_ids, int count);

/* Full recovery */
int eb_recovery_run(eb_txn_mgr *mgr, eb_wal *wal);

/* Checkpointing */
int eb_txn_checkpoint(eb_txn_mgr *mgr);
int eb_txn_checkpoint_async(eb_txn_mgr *mgr);

/* ============================================================================
 * Utilities
 * ============================================================================ */

/* Lock mode compatibility */
bool eb_lock_compatible(eb_lock_mode held, eb_lock_mode requested);
const char *eb_lock_mode_name(eb_lock_mode mode);
const char *eb_txn_state_name(eb_txn_state state);
const char *eb_isolation_name(eb_isolation level);

/* Resource helpers */
eb_lock_resource eb_lock_resource_table(uint32_t table_id);
eb_lock_resource eb_lock_resource_page(uint32_t table_id, uint32_t page_id);
eb_lock_resource eb_lock_resource_row(uint32_t table_id, uint64_t row_id);
uint64_t eb_lock_resource_hash(eb_lock_resource *resource);
bool eb_lock_resource_equals(eb_lock_resource *a, eb_lock_resource *b);

/* Statistics */
void eb_txn_mgr_stats(eb_txn_mgr *mgr, uint64_t *started, uint64_t *committed,
                      uint64_t *aborted);
void eb_lock_mgr_stats(eb_lock_mgr *mgr, uint64_t *acquired, uint64_t *released,
                       uint64_t *deadlocks, uint64_t *waits);

#endif /* EBLITE_TXN_H */
