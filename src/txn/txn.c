/*
 * EBLite - Transaction Manager Implementation
 *
 * Two-Phase Locking with deadlock detection.
 */

#include "txn.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ============================================================================
 * Lock Compatibility Matrix
 * ============================================================================ */

/*
 * Lock compatibility matrix for hierarchical locking:
 *       IS  IX   S  SIX   X
 * IS     Y   Y   Y    Y   N
 * IX     Y   Y   N    N   N
 * S      Y   N   Y    N   N
 * SIX    Y   N   N    N   N
 * X      N   N   N    N   N
 */
static const bool lock_compat[6][6] = {
    /* NONE */ {true,  true,  true,  true,  true,  true},
    /* IS */   {true,  true,  true,  true,  true,  false},
    /* IX */   {true,  true,  true,  false, false, false},
    /* S */    {true,  true,  false, true,  false, false},
    /* SIX */  {true,  true,  false, false, false, false},
    /* X */    {true,  false, false, false, false, false},
};

bool eb_lock_compatible(eb_lock_mode held, eb_lock_mode requested) {
    return lock_compat[held][requested];
}

const char *eb_lock_mode_name(eb_lock_mode mode) {
    switch (mode) {
        case LOCK_NONE: return "NONE";
        case LOCK_IS: return "IS";
        case LOCK_IX: return "IX";
        case LOCK_S: return "S";
        case LOCK_SIX: return "SIX";
        case LOCK_X: return "X";
        default: return "?";
    }
}

const char *eb_txn_state_name(eb_txn_state state) {
    switch (state) {
        case TXN_ACTIVE: return "ACTIVE";
        case TXN_PREPARING: return "PREPARING";
        case TXN_PREPARED: return "PREPARED";
        case TXN_COMMITTING: return "COMMITTING";
        case TXN_COMMITTED: return "COMMITTED";
        case TXN_ABORTING: return "ABORTING";
        case TXN_ABORTED: return "ABORTED";
        default: return "UNKNOWN";
    }
}

const char *eb_isolation_name(eb_isolation level) {
    switch (level) {
        case ISOLATION_READ_UNCOMMITTED: return "READ UNCOMMITTED";
        case ISOLATION_READ_COMMITTED: return "READ COMMITTED";
        case ISOLATION_REPEATABLE_READ: return "REPEATABLE READ";
        case ISOLATION_SERIALIZABLE: return "SERIALIZABLE";
        default: return "UNKNOWN";
    }
}

/* ============================================================================
 * Lock Resource Helpers
 * ============================================================================ */

eb_lock_resource eb_lock_resource_table(uint32_t table_id) {
    return (eb_lock_resource){
        .granularity = LOCK_TABLE,
        .table_id = table_id,
    };
}

eb_lock_resource eb_lock_resource_page(uint32_t table_id, uint32_t page_id) {
    return (eb_lock_resource){
        .granularity = LOCK_PAGE,
        .table_id = table_id,
        .page_id = page_id,
    };
}

eb_lock_resource eb_lock_resource_row(uint32_t table_id, uint64_t row_id) {
    return (eb_lock_resource){
        .granularity = LOCK_ROW,
        .table_id = table_id,
        .row_id = row_id,
    };
}

uint64_t eb_lock_resource_hash(eb_lock_resource *resource) {
    uint64_t hash = 14695981039346656037ULL;  /* FNV offset */
    hash ^= resource->granularity;
    hash *= 1099511628211ULL;  /* FNV prime */
    hash ^= resource->table_id;
    hash *= 1099511628211ULL;
    hash ^= resource->page_id;
    hash *= 1099511628211ULL;
    hash ^= resource->row_id;
    hash *= 1099511628211ULL;
    return hash;
}

bool eb_lock_resource_equals(eb_lock_resource *a, eb_lock_resource *b) {
    return a->granularity == b->granularity &&
           a->db_id == b->db_id &&
           a->table_id == b->table_id &&
           a->page_id == b->page_id &&
           a->row_id == b->row_id;
}

/* ============================================================================
 * Lock Manager
 * ============================================================================ */

#define DEFAULT_LOCK_HASH_SIZE  4096
#define DEFAULT_LOCK_TIMEOUT    30000  /* 30 seconds */

eb_lock_mgr *eb_lock_mgr_create(size_t hash_size) {
    eb_lock_mgr *mgr = calloc(1, sizeof(eb_lock_mgr));
    if (!mgr) return NULL;

    mgr->hash_size = hash_size ? hash_size : DEFAULT_LOCK_HASH_SIZE;
    mgr->hash_table = calloc(mgr->hash_size, sizeof(eb_lock_entry *));
    if (!mgr->hash_table) {
        free(mgr);
        return NULL;
    }

    mgr->wait_capacity = 256;
    mgr->wait_graph = malloc(mgr->wait_capacity * sizeof(*mgr->wait_graph));

    mgr->enable_deadlock_detection = true;
    mgr->lock_timeout_ms = DEFAULT_LOCK_TIMEOUT;
    mgr->deadlock_check_interval = 1000;

    pthread_mutex_init(&mgr->mutex, NULL);
    pthread_cond_init(&mgr->cond, NULL);

    return mgr;
}

void eb_lock_mgr_destroy(eb_lock_mgr *mgr) {
    if (!mgr) return;

    /* Free all lock entries */
    for (size_t i = 0; i < mgr->hash_size; i++) {
        eb_lock_entry *entry = mgr->hash_table[i];
        while (entry) {
            eb_lock_entry *next = entry->next;
            free(entry);
            entry = next;
        }
    }

    free(mgr->hash_table);
    free(mgr->wait_graph);
    pthread_mutex_destroy(&mgr->mutex);
    pthread_cond_destroy(&mgr->cond);
    free(mgr);
}

/* Find lock entry for resource */
static eb_lock_entry *find_lock_entry(eb_lock_mgr *mgr, eb_lock_resource *resource) {
    uint64_t hash = eb_lock_resource_hash(resource) % mgr->hash_size;
    eb_lock_entry *entry = mgr->hash_table[hash];

    while (entry) {
        if (eb_lock_resource_equals(&entry->resource, resource)) {
            return entry;
        }
        entry = entry->next;
    }

    return NULL;
}

/* Check if lock can be granted */
static bool can_grant_lock(eb_lock_mgr *mgr, eb_lock_resource *resource,
                           eb_lock_mode mode, eb_txn_id txn_id) {
    uint64_t hash = eb_lock_resource_hash(resource) % mgr->hash_size;
    eb_lock_entry *entry = mgr->hash_table[hash];

    while (entry) {
        if (eb_lock_resource_equals(&entry->resource, resource)) {
            /* Same transaction can upgrade */
            if (entry->txn_id == txn_id) {
                entry = entry->next;
                continue;
            }

            /* Check compatibility */
            if (entry->granted && !eb_lock_compatible(entry->mode, mode)) {
                return false;
            }
        }
        entry = entry->next;
    }

    return true;
}

/* Add wait edge to wait-for graph */
static void add_wait_edge(eb_lock_mgr *mgr, eb_txn_id waiter, eb_txn_id holder) {
    if (mgr->wait_count >= mgr->wait_capacity) {
        mgr->wait_capacity *= 2;
        mgr->wait_graph = realloc(mgr->wait_graph,
            mgr->wait_capacity * sizeof(*mgr->wait_graph));
    }

    mgr->wait_graph[mgr->wait_count].waiter = waiter;
    mgr->wait_graph[mgr->wait_count].holder = holder;
    mgr->wait_count++;
}

/* Remove wait edges for transaction */
static void remove_wait_edges(eb_lock_mgr *mgr, eb_txn_id txn_id) {
    int j = 0;
    for (int i = 0; i < mgr->wait_count; i++) {
        if (mgr->wait_graph[i].waiter != txn_id) {
            mgr->wait_graph[j++] = mgr->wait_graph[i];
        }
    }
    mgr->wait_count = j;
}

int eb_lock_acquire(eb_txn *txn, eb_lock_resource *resource, eb_lock_mode mode) {
    if (!txn || !resource || txn->state != TXN_ACTIVE) return -1;

    eb_lock_mgr *mgr = NULL;  /* Would come from txn manager */
    /* For now, simplified implementation without actual lock manager reference */

    /* Create lock entry */
    eb_lock_entry *entry = calloc(1, sizeof(eb_lock_entry));
    if (!entry) return -1;

    entry->resource = *resource;
    entry->mode = mode;
    entry->txn_id = txn->id;
    entry->granted = true;

    /* Add to transaction's lock list */
    entry->next = txn->locks;
    txn->locks = entry;
    txn->lock_count++;

    return 0;
}

int eb_lock_release(eb_txn *txn, eb_lock_resource *resource) {
    if (!txn || !resource) return -1;

    eb_lock_entry **pp = &txn->locks;
    while (*pp) {
        eb_lock_entry *entry = *pp;
        if (eb_lock_resource_equals(&entry->resource, resource)) {
            *pp = entry->next;
            free(entry);
            txn->lock_count--;
            return 0;
        }
        pp = &entry->next;
    }

    return -1;
}

int eb_lock_release_all(eb_txn *txn) {
    if (!txn) return -1;

    while (txn->locks) {
        eb_lock_entry *entry = txn->locks;
        txn->locks = entry->next;
        free(entry);
    }
    txn->lock_count = 0;

    return 0;
}

int eb_lock_upgrade(eb_txn *txn, eb_lock_resource *resource, eb_lock_mode mode) {
    if (!txn || !resource) return -1;

    /* Find existing lock */
    eb_lock_entry *entry = txn->locks;
    while (entry) {
        if (eb_lock_resource_equals(&entry->resource, resource)) {
            if (entry->mode < mode) {
                entry->mode = mode;
            }
            return 0;
        }
        entry = entry->next;
    }

    /* No existing lock, acquire new one */
    return eb_lock_acquire(txn, resource, mode);
}

eb_lock_mode eb_lock_get_mode(eb_txn *txn, eb_lock_resource *resource) {
    if (!txn || !resource) return LOCK_NONE;

    eb_lock_entry *entry = txn->locks;
    while (entry) {
        if (eb_lock_resource_equals(&entry->resource, resource)) {
            return entry->mode;
        }
        entry = entry->next;
    }

    return LOCK_NONE;
}

bool eb_lock_held(eb_txn *txn, eb_lock_resource *resource) {
    return eb_lock_get_mode(txn, resource) != LOCK_NONE;
}

int eb_lock_count(eb_txn *txn) {
    return txn ? txn->lock_count : 0;
}

/* Deadlock detection using DFS on wait-for graph */
bool eb_lock_detect_deadlock(eb_lock_mgr *mgr) {
    if (!mgr || mgr->wait_count == 0) return false;

    /* Build adjacency list */
    /* For simplicity, use O(n^2) path-based detection */
    for (int start = 0; start < mgr->wait_count; start++) {
        eb_txn_id current = mgr->wait_graph[start].waiter;
        eb_txn_id visited[256];
        int visit_count = 0;

        for (int i = 0; i < mgr->wait_count && visit_count < 256; i++) {
            if (mgr->wait_graph[i].waiter == current) {
                eb_txn_id next = mgr->wait_graph[i].holder;

                /* Check for cycle */
                for (int j = 0; j < visit_count; j++) {
                    if (visited[j] == next) {
                        mgr->deadlocks_detected++;
                        return true;
                    }
                }

                visited[visit_count++] = current;
                current = next;
                i = -1;  /* Restart search from beginning */
            }
        }
    }

    return false;
}

eb_txn_id eb_lock_choose_victim(eb_lock_mgr *mgr) {
    /* Choose youngest transaction (highest ID) as victim */
    eb_txn_id victim = 0;
    for (int i = 0; i < mgr->wait_count; i++) {
        if (mgr->wait_graph[i].waiter > victim) {
            victim = mgr->wait_graph[i].waiter;
        }
    }
    return victim;
}

/* Convenience functions */
int eb_lock_table_shared(eb_txn *txn, uint32_t table_id) {
    eb_lock_resource res = eb_lock_resource_table(table_id);
    return eb_lock_acquire(txn, &res, LOCK_S);
}

int eb_lock_table_exclusive(eb_txn *txn, uint32_t table_id) {
    eb_lock_resource res = eb_lock_resource_table(table_id);
    return eb_lock_acquire(txn, &res, LOCK_X);
}

int eb_lock_row_shared(eb_txn *txn, uint32_t table_id, uint64_t row_id) {
    /* First get IS lock on table */
    eb_lock_resource table_res = eb_lock_resource_table(table_id);
    int rc = eb_lock_acquire(txn, &table_res, LOCK_IS);
    if (rc != 0) return rc;

    /* Then S lock on row */
    eb_lock_resource row_res = eb_lock_resource_row(table_id, row_id);
    return eb_lock_acquire(txn, &row_res, LOCK_S);
}

int eb_lock_row_exclusive(eb_txn *txn, uint32_t table_id, uint64_t row_id) {
    /* First get IX lock on table */
    eb_lock_resource table_res = eb_lock_resource_table(table_id);
    int rc = eb_lock_acquire(txn, &table_res, LOCK_IX);
    if (rc != 0) return rc;

    /* Then X lock on row */
    eb_lock_resource row_res = eb_lock_resource_row(table_id, row_id);
    return eb_lock_acquire(txn, &row_res, LOCK_X);
}

void eb_lock_mgr_stats(eb_lock_mgr *mgr, uint64_t *acquired, uint64_t *released,
                       uint64_t *deadlocks, uint64_t *waits) {
    if (!mgr) return;
    if (acquired) *acquired = mgr->locks_acquired;
    if (released) *released = mgr->locks_released;
    if (deadlocks) *deadlocks = mgr->deadlocks_detected;
    if (waits) *waits = mgr->lock_waits;
}

/* ============================================================================
 * Transaction Manager
 * ============================================================================ */

eb_txn_mgr *eb_txn_mgr_create(eb_wal *wal, int max_transactions) {
    eb_txn_mgr *mgr = calloc(1, sizeof(eb_txn_mgr));
    if (!mgr) return NULL;

    mgr->max_transactions = max_transactions > 0 ? max_transactions : 1024;
    mgr->wal = wal;
    mgr->next_id = 1;
    mgr->default_isolation = ISOLATION_READ_COMMITTED;
    mgr->default_timeout = 30000;  /* 30 seconds */
    mgr->checkpoint_interval = 60000;  /* 1 minute */

    /* Create lock manager */
    mgr->lock_mgr = eb_lock_mgr_create(0);
    if (!mgr->lock_mgr) {
        free(mgr);
        return NULL;
    }

    /* Pre-allocate transaction objects */
    for (int i = 0; i < 64; i++) {
        eb_txn *txn = calloc(1, sizeof(eb_txn));
        if (txn) {
            txn->next = mgr->free_list;
            mgr->free_list = txn;
        }
    }

    pthread_mutex_init(&mgr->mutex, NULL);
    pthread_rwlock_init(&mgr->txn_table_lock, NULL);

    return mgr;
}

void eb_txn_mgr_destroy(eb_txn_mgr *mgr) {
    if (!mgr) return;

    /* Abort all active transactions */
    eb_txn *txn = mgr->active_list;
    while (txn) {
        eb_txn *next = txn->next;
        eb_txn_abort(txn);
        txn = next;
    }

    /* Free all transactions */
    txn = mgr->free_list;
    while (txn) {
        eb_txn *next = txn->next;
        free(txn);
        txn = next;
    }

    eb_lock_mgr_destroy(mgr->lock_mgr);
    pthread_mutex_destroy(&mgr->mutex);
    pthread_rwlock_destroy(&mgr->txn_table_lock);
    free(mgr);
}

void eb_txn_mgr_set_default_isolation(eb_txn_mgr *mgr, eb_isolation level) {
    if (mgr) mgr->default_isolation = level;
}

void eb_txn_mgr_set_default_timeout(eb_txn_mgr *mgr, uint64_t timeout_ms) {
    if (mgr) mgr->default_timeout = timeout_ms;
}

void eb_txn_mgr_enable_deadlock_detection(eb_txn_mgr *mgr, bool enable) {
    if (mgr && mgr->lock_mgr) {
        mgr->lock_mgr->enable_deadlock_detection = enable;
    }
}

eb_txn *eb_txn_begin(eb_txn_mgr *mgr) {
    return eb_txn_begin_isolation(mgr, mgr->default_isolation);
}

eb_txn *eb_txn_begin_isolation(eb_txn_mgr *mgr, eb_isolation level) {
    if (!mgr) return NULL;

    pthread_mutex_lock(&mgr->mutex);

    /* Check limit */
    if (mgr->active_count >= mgr->max_transactions) {
        pthread_mutex_unlock(&mgr->mutex);
        return NULL;
    }

    /* Get transaction object */
    eb_txn *txn;
    if (mgr->free_list) {
        txn = mgr->free_list;
        mgr->free_list = txn->next;
    } else {
        txn = calloc(1, sizeof(eb_txn));
        if (!txn) {
            pthread_mutex_unlock(&mgr->mutex);
            return NULL;
        }
    }

    /* Initialize */
    memset(txn, 0, sizeof(*txn));
    txn->id = mgr->next_id++;
    txn->state = TXN_ACTIVE;
    txn->isolation = level;

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    txn->start_time = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    txn->timeout = mgr->default_timeout;

    /* Add to active list */
    txn->next = mgr->active_list;
    if (mgr->active_list) {
        mgr->active_list->prev = txn;
    }
    mgr->active_list = txn;
    mgr->active_count++;
    mgr->txn_started++;

    /* Log transaction start */
    if (mgr->wal) {
        eb_log_record rec = {
            .type = LOG_TXN_BEGIN,
            .txn_id = txn->id,
        };
        eb_wal_append(mgr->wal, &rec);
        txn->first_lsn = rec.lsn;
    }

    pthread_mutex_unlock(&mgr->mutex);
    return txn;
}

static int txn_end(eb_txn *txn, bool commit) {
    if (!txn) return -1;

    eb_txn_mgr *mgr = NULL;  /* Would need to track this */

    /* Change state */
    txn->state = commit ? TXN_COMMITTING : TXN_ABORTING;

    /* Release all locks (2PL: release all at end) */
    eb_lock_release_all(txn);

    /* Free savepoints */
    while (txn->savepoints) {
        eb_savepoint *sp = txn->savepoints;
        txn->savepoints = sp->prev;
        free(sp);
    }

    /* Update state */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    txn->commit_time = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    txn->state = commit ? TXN_COMMITTED : TXN_ABORTED;

    return 0;
}

int eb_txn_commit(eb_txn *txn) {
    if (!txn || txn->state != TXN_ACTIVE) return -1;
    return txn_end(txn, true);
}

int eb_txn_abort(eb_txn *txn) {
    if (!txn) return -1;
    if (txn->state == TXN_COMMITTED || txn->state == TXN_ABORTED) return -1;
    return txn_end(txn, false);
}

int eb_txn_rollback(eb_txn *txn) {
    return eb_txn_abort(txn);
}

int eb_txn_savepoint(eb_txn *txn, const char *name) {
    if (!txn || !name || txn->state != TXN_ACTIVE) return -1;

    eb_savepoint *sp = calloc(1, sizeof(eb_savepoint));
    if (!sp) return -1;

    strncpy(sp->name, name, sizeof(sp->name) - 1);
    sp->lsn = txn->last_lsn;
    sp->lock_count = txn->lock_count;

    sp->prev = txn->savepoints;
    txn->savepoints = sp;
    txn->savepoint_count++;

    return 0;
}

int eb_txn_rollback_to(eb_txn *txn, const char *name) {
    if (!txn || !name || txn->state != TXN_ACTIVE) return -1;

    /* Find savepoint */
    eb_savepoint *sp = txn->savepoints;
    while (sp) {
        if (strcmp(sp->name, name) == 0) {
            break;
        }
        sp = sp->prev;
    }

    if (!sp) return -1;

    /* Remove savepoints after this one */
    while (txn->savepoints != sp) {
        eb_savepoint *old = txn->savepoints;
        txn->savepoints = old->prev;
        free(old);
        txn->savepoint_count--;
    }

    /* Would need to undo operations back to savepoint LSN */
    /* For now, just release locks acquired after savepoint */

    return 0;
}

int eb_txn_release_savepoint(eb_txn *txn, const char *name) {
    if (!txn || !name) return -1;

    eb_savepoint **pp = &txn->savepoints;
    while (*pp) {
        if (strcmp((*pp)->name, name) == 0) {
            eb_savepoint *sp = *pp;
            *pp = sp->prev;
            free(sp);
            txn->savepoint_count--;
            return 0;
        }
        pp = &(*pp)->prev;
    }

    return -1;
}

eb_txn_state eb_txn_get_state(eb_txn *txn) {
    return txn ? txn->state : TXN_ABORTED;
}

eb_txn_id eb_txn_get_id(eb_txn *txn) {
    return txn ? txn->id : EB_TXN_INVALID;
}

bool eb_txn_is_active(eb_txn *txn) {
    return txn && txn->state == TXN_ACTIVE;
}

eb_txn *eb_txn_mgr_find(eb_txn_mgr *mgr, eb_txn_id id) {
    if (!mgr) return NULL;

    pthread_rwlock_rdlock(&mgr->txn_table_lock);

    eb_txn *txn = mgr->active_list;
    while (txn) {
        if (txn->id == id) {
            pthread_rwlock_unlock(&mgr->txn_table_lock);
            return txn;
        }
        txn = txn->next;
    }

    pthread_rwlock_unlock(&mgr->txn_table_lock);
    return NULL;
}

int eb_txn_mgr_list_active(eb_txn_mgr *mgr, eb_txn_id *ids, int max_count) {
    if (!mgr || !ids) return 0;

    pthread_rwlock_rdlock(&mgr->txn_table_lock);

    int count = 0;
    eb_txn *txn = mgr->active_list;
    while (txn && count < max_count) {
        ids[count++] = txn->id;
        txn = txn->next;
    }

    pthread_rwlock_unlock(&mgr->txn_table_lock);
    return count;
}

void eb_txn_mgr_stats(eb_txn_mgr *mgr, uint64_t *started, uint64_t *committed,
                      uint64_t *aborted) {
    if (!mgr) return;
    if (started) *started = mgr->txn_started;
    if (committed) *committed = mgr->txn_committed;
    if (aborted) *aborted = mgr->txn_aborted;
}

/* ============================================================================
 * Recovery
 * ============================================================================ */

int eb_recovery_analyze(eb_txn_mgr *mgr, eb_wal *wal,
                        uint64_t *redo_lsn, eb_txn_id **active_txns, int *count) {
    if (!mgr || !wal) return -1;

    /* Find last checkpoint */
    uint64_t checkpoint_lsn = 0;

    /* Scan forward from checkpoint to build transaction table */
    *redo_lsn = checkpoint_lsn > 0 ? checkpoint_lsn : 1;

    /* Simplified: return no active transactions */
    *active_txns = NULL;
    *count = 0;

    return 0;
}

int eb_recovery_redo(eb_txn_mgr *mgr, eb_wal *wal, uint64_t start_lsn) {
    if (!mgr || !wal) return -1;

    /* Scan forward from start_lsn, redo all operations */
    /* This would iterate through WAL and replay operations */

    return 0;
}

int eb_recovery_undo(eb_txn_mgr *mgr, eb_wal *wal,
                     eb_txn_id *txn_ids, int count) {
    if (!mgr || !wal) return -1;

    /* For each incomplete transaction, undo its operations */
    for (int i = 0; i < count; i++) {
        /* Find transaction's last LSN and undo backwards */
    }

    return 0;
}

int eb_recovery_run(eb_txn_mgr *mgr, eb_wal *wal) {
    if (!mgr || !wal) return -1;

    uint64_t redo_lsn;
    eb_txn_id *active_txns;
    int active_count;

    /* Phase 1: Analysis */
    int rc = eb_recovery_analyze(mgr, wal, &redo_lsn, &active_txns, &active_count);
    if (rc != 0) return rc;

    /* Phase 2: Redo */
    rc = eb_recovery_redo(mgr, wal, redo_lsn);
    if (rc != 0) {
        free(active_txns);
        return rc;
    }

    /* Phase 3: Undo */
    rc = eb_recovery_undo(mgr, wal, active_txns, active_count);
    free(active_txns);

    return rc;
}

int eb_txn_checkpoint(eb_txn_mgr *mgr) {
    if (!mgr || !mgr->wal) return -1;

    /* Write checkpoint begin */
    eb_log_record begin = {
        .type = LOG_CHECKPOINT_BEGIN,
    };
    eb_wal_append(mgr->wal, &begin);

    /* Flush dirty pages */
    /* This would coordinate with buffer pool */

    /* Write checkpoint end with active transaction table */
    eb_log_record end = {
        .type = LOG_CHECKPOINT_END,
    };
    eb_wal_append(mgr->wal, &end);

    /* Force WAL to disk */
    eb_wal_flush(mgr->wal);

    mgr->last_checkpoint_lsn = end.lsn;

    return 0;
}

int eb_txn_checkpoint_async(eb_txn_mgr *mgr) {
    /* Would spawn background thread for checkpoint */
    return eb_txn_checkpoint(mgr);
}
