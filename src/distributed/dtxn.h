/*
 * EBLite - Distributed Transactions
 *
 * Two-Phase Commit (2PC) for cross-shard transactions:
 * - Coordinator for transaction orchestration
 * - Participant protocol implementation
 * - Distributed deadlock detection
 * - Recovery from coordinator/participant failures
 */

#ifndef EBLITE_DISTRIBUTED_DTXN_H
#define EBLITE_DISTRIBUTED_DTXN_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

#include "rpc.h"
#include "cluster.h"
#include "shard.h"

/* Forward declarations */
typedef struct eb_dtxn_mgr eb_dtxn_mgr;
typedef struct eb_dtxn eb_dtxn;
typedef struct eb_dtxn_participant eb_dtxn_participant;

/* Maximum participants per transaction */
#define EB_DTXN_MAX_PARTICIPANTS    16

/* Transaction states (coordinator view) */
typedef enum eb_dtxn_state {
    DTXN_STATE_INIT,            /* Transaction initialized */
    DTXN_STATE_ACTIVE,          /* Transaction active, executing */
    DTXN_STATE_PREPARING,       /* Prepare phase in progress */
    DTXN_STATE_PREPARED,        /* All participants prepared */
    DTXN_STATE_COMMITTING,      /* Commit phase in progress */
    DTXN_STATE_COMMITTED,       /* Transaction committed */
    DTXN_STATE_ABORTING,        /* Abort phase in progress */
    DTXN_STATE_ABORTED,         /* Transaction aborted */
    DTXN_STATE_FAILED,          /* Transaction failed (unknown) */
} eb_dtxn_state;

/* Participant states */
typedef enum eb_dtxn_participant_state {
    DTXN_PART_UNKNOWN,          /* Unknown state */
    DTXN_PART_EXECUTING,        /* Executing operations */
    DTXN_PART_PREPARED,         /* Prepared to commit */
    DTXN_PART_COMMITTED,        /* Committed */
    DTXN_PART_ABORTED,          /* Aborted */
    DTXN_PART_FAILED,           /* Failed to respond */
} eb_dtxn_participant_state;

/* Transaction operation */
typedef struct eb_dtxn_op {
    uint32_t shard_id;          /* Target shard */
    uint64_t node_id;           /* Target node */

    uint8_t *data;              /* Operation data */
    size_t data_len;

    /* Result */
    bool executed;
    int result_code;
    uint8_t *result_data;
    size_t result_len;
} eb_dtxn_op;

/* Transaction participant */
struct eb_dtxn_participant {
    uint64_t node_id;           /* Participant node ID */
    uint32_t shard_id;          /* Shard on this participant */
    char addr[64];              /* Node address */
    uint16_t port;              /* Node port */

    eb_dtxn_participant_state state;

    /* Operations for this participant */
    eb_dtxn_op *ops;
    int op_count;
    int op_capacity;

    /* Timing */
    uint64_t prepare_sent;
    uint64_t prepare_acked;
    uint64_t commit_sent;
    uint64_t commit_acked;

    /* For recovery */
    bool needs_recovery;
    int retry_count;
};

/* Distributed transaction */
struct eb_dtxn {
    uint64_t id;                /* Global transaction ID */
    uint64_t coordinator_id;    /* Coordinator node ID */

    eb_dtxn_state state;

    /* Participants */
    eb_dtxn_participant participants[EB_DTXN_MAX_PARTICIPANTS];
    int participant_count;

    /* Timing */
    uint64_t started_at;
    uint64_t prepared_at;
    uint64_t committed_at;
    uint64_t timeout_ms;

    /* For durability */
    bool logged_prepare;
    bool logged_commit;

    /* Callback for async operations */
    void (*callback)(void *ctx, eb_dtxn *txn, int result);
    void *callback_ctx;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_cond_t cond;
};

/* Distributed transaction manager configuration */
typedef struct eb_dtxn_mgr_config {
    uint64_t node_id;           /* This node's ID */
    eb_cluster *cluster;
    eb_rpc_client *rpc_client;
    eb_shard_mgr *shard_mgr;

    /* Timeouts */
    int prepare_timeout_ms;     /* Timeout for prepare phase */
    int commit_timeout_ms;      /* Timeout for commit phase */
    int recovery_interval_ms;   /* Interval for recovery checks */

    /* Durability */
    char *log_path;             /* Transaction log path */
    bool sync_log;              /* Sync log on each write */

    /* Concurrency */
    int max_concurrent_txns;    /* Max concurrent transactions */
} eb_dtxn_mgr_config;

/* Distributed transaction manager */
struct eb_dtxn_mgr {
    eb_dtxn_mgr_config config;

    /* Active transactions */
    eb_dtxn **txns;
    int txn_count;
    int txn_capacity;

    /* ID generation */
    uint64_t next_txn_id;

    /* Transaction log */
    int log_fd;

    /* RPC server for participant protocol */
    eb_rpc_server *rpc_server;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_t recovery_thread;
    pthread_t timeout_thread;
    bool running;

    /* Statistics */
    uint64_t txns_started;
    uint64_t txns_committed;
    uint64_t txns_aborted;
    uint64_t txns_failed;
};

/* Prepare request/response */
typedef struct eb_dtxn_prepare_req {
    uint64_t txn_id;
    uint64_t coordinator_id;
    uint8_t *ops_data;          /* Serialized operations */
    size_t ops_len;
} eb_dtxn_prepare_req;

typedef struct eb_dtxn_prepare_resp {
    uint64_t txn_id;
    bool prepared;              /* true = prepared, false = abort */
    int error_code;
    char error_msg[256];
} eb_dtxn_prepare_resp;

/* Commit/abort request/response */
typedef struct eb_dtxn_decision_req {
    uint64_t txn_id;
    uint64_t coordinator_id;
    bool commit;                /* true = commit, false = abort */
} eb_dtxn_decision_req;

typedef struct eb_dtxn_decision_resp {
    uint64_t txn_id;
    bool success;
    int error_code;
} eb_dtxn_decision_resp;

/* ============================================================================
 * Distributed Transaction Manager API
 * ============================================================================ */

/* Create/destroy transaction manager */
eb_dtxn_mgr *eb_dtxn_mgr_create(eb_dtxn_mgr_config *config);
void eb_dtxn_mgr_destroy(eb_dtxn_mgr *mgr);

/* Start/stop transaction manager */
int eb_dtxn_mgr_start(eb_dtxn_mgr *mgr);
int eb_dtxn_mgr_stop(eb_dtxn_mgr *mgr);

/* ============================================================================
 * Transaction API
 * ============================================================================ */

/* Begin distributed transaction */
eb_dtxn *eb_dtxn_begin(eb_dtxn_mgr *mgr);

/* Add operation to transaction */
int eb_dtxn_add_op(eb_dtxn *txn, uint32_t shard_id,
                   const uint8_t *data, size_t len);

/* Execute operations (prepare phase) */
int eb_dtxn_prepare(eb_dtxn_mgr *mgr, eb_dtxn *txn);

/* Commit transaction (commit phase) */
int eb_dtxn_commit(eb_dtxn_mgr *mgr, eb_dtxn *txn);

/* Abort transaction */
int eb_dtxn_abort(eb_dtxn_mgr *mgr, eb_dtxn *txn);

/* Wait for transaction to complete */
int eb_dtxn_wait(eb_dtxn *txn, int timeout_ms);

/* Get transaction state */
eb_dtxn_state eb_dtxn_get_state(eb_dtxn *txn);

/* Get transaction result */
int eb_dtxn_get_result(eb_dtxn *txn, int participant_idx,
                       uint8_t **data, size_t *len);

/* ============================================================================
 * One-Shot Transaction API
 * ============================================================================ */

/* Execute transaction in one call (begin + prepare + commit) */
int eb_dtxn_execute(eb_dtxn_mgr *mgr, eb_dtxn_op *ops, int op_count,
                    eb_dtxn **txn_out);

/* Async execute with callback */
int eb_dtxn_execute_async(eb_dtxn_mgr *mgr, eb_dtxn_op *ops, int op_count,
                          void (*callback)(void *ctx, eb_dtxn *txn, int result),
                          void *ctx);

/* ============================================================================
 * Participant API (for receiving 2PC messages)
 * ============================================================================ */

/* Handle prepare request (called by RPC handler) */
int eb_dtxn_handle_prepare(eb_dtxn_mgr *mgr, eb_dtxn_prepare_req *req,
                           eb_dtxn_prepare_resp *resp);

/* Handle commit/abort request (called by RPC handler) */
int eb_dtxn_handle_decision(eb_dtxn_mgr *mgr, eb_dtxn_decision_req *req,
                            eb_dtxn_decision_resp *resp);

/* ============================================================================
 * Recovery API
 * ============================================================================ */

/* Recover in-doubt transactions */
int eb_dtxn_recover(eb_dtxn_mgr *mgr);

/* Get in-doubt transactions */
int eb_dtxn_get_in_doubt(eb_dtxn_mgr *mgr, eb_dtxn ***txns, int *count);

/* Manually resolve in-doubt transaction */
int eb_dtxn_resolve(eb_dtxn_mgr *mgr, uint64_t txn_id, bool commit);

/* ============================================================================
 * Distributed Deadlock Detection
 * ============================================================================ */

/* Deadlock detection result */
typedef struct eb_dtxn_deadlock {
    uint64_t *txn_ids;          /* Transactions in cycle */
    int txn_count;
    uint64_t victim_id;         /* Selected victim to abort */
} eb_dtxn_deadlock;

/* Check for deadlocks */
int eb_dtxn_detect_deadlock(eb_dtxn_mgr *mgr, eb_dtxn_deadlock **deadlock);

/* Free deadlock result */
void eb_dtxn_deadlock_free(eb_dtxn_deadlock *deadlock);

/* ============================================================================
 * Statistics API
 * ============================================================================ */

typedef struct eb_dtxn_stats {
    uint64_t txns_started;
    uint64_t txns_committed;
    uint64_t txns_aborted;
    uint64_t txns_failed;
    uint64_t txns_in_flight;

    /* Timing */
    uint64_t avg_prepare_time_us;
    uint64_t avg_commit_time_us;
    uint64_t avg_total_time_us;

    /* Failures */
    uint64_t prepare_timeouts;
    uint64_t commit_timeouts;
    uint64_t participant_failures;
} eb_dtxn_stats;

int eb_dtxn_get_stats(eb_dtxn_mgr *mgr, eb_dtxn_stats *stats);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_dtxn_state_name(eb_dtxn_state state);
const char *eb_dtxn_participant_state_name(eb_dtxn_participant_state state);

/* Generate globally unique transaction ID */
uint64_t eb_dtxn_generate_id(eb_dtxn_mgr *mgr);

#endif /* EBLITE_DISTRIBUTED_DTXN_H */
