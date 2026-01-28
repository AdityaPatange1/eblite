/*
 * EBLite - Replication
 *
 * Data replication across nodes:
 * - Synchronous replication for strong consistency
 * - Asynchronous replication for performance
 * - Read replicas with lag monitoring
 * - Automatic failover
 */

#ifndef EBLITE_DISTRIBUTED_REPLICA_H
#define EBLITE_DISTRIBUTED_REPLICA_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

#include "rpc.h"
#include "cluster.h"

/* Forward declarations */
typedef struct eb_replica_mgr eb_replica_mgr;
typedef struct eb_replica_group eb_replica_group;
typedef struct eb_replica eb_replica;

/* Maximum replicas per group */
#define EB_REPLICA_MAX_PER_GROUP    5

/* Replication modes */
typedef enum eb_replica_mode {
    REPLICA_MODE_SYNC,          /* Synchronous (wait for all) */
    REPLICA_MODE_SEMI_SYNC,     /* Semi-sync (wait for quorum) */
    REPLICA_MODE_ASYNC,         /* Asynchronous (fire and forget) */
} eb_replica_mode;

/* Replica states */
typedef enum eb_replica_state {
    REPLICA_STATE_INIT,         /* Initializing */
    REPLICA_STATE_SYNCING,      /* Initial sync in progress */
    REPLICA_STATE_STREAMING,    /* Streaming replication active */
    REPLICA_STATE_LAGGING,      /* Behind but catching up */
    REPLICA_STATE_DISCONNECTED, /* Not connected */
    REPLICA_STATE_FAILED,       /* Failed, needs intervention */
} eb_replica_state;

/* Replica role */
typedef enum eb_replica_role {
    REPLICA_ROLE_PRIMARY,       /* Primary (accepts writes) */
    REPLICA_ROLE_REPLICA,       /* Read replica */
    REPLICA_ROLE_WITNESS,       /* Vote-only (no data) */
} eb_replica_role;

/* Replication log entry */
typedef struct eb_replica_log_entry {
    uint64_t lsn;               /* Log sequence number */
    uint64_t term;              /* Raft term */
    uint64_t timestamp;         /* Entry timestamp */

    uint8_t *data;              /* Entry data */
    size_t data_len;

    /* Transaction info */
    uint64_t txn_id;
    bool is_commit;
} eb_replica_log_entry;

/* Replication position */
typedef struct eb_replica_position {
    uint64_t lsn;               /* Current LSN */
    uint64_t term;              /* Current term */
    uint64_t timestamp;         /* Position timestamp */
} eb_replica_position;

/* Replica node */
struct eb_replica {
    uint64_t node_id;           /* Node ID */
    char addr[64];              /* Address */
    uint16_t port;              /* Port */

    eb_replica_role role;
    eb_replica_state state;

    /* Replication position */
    eb_replica_position position;

    /* Lag information */
    int64_t lag_bytes;          /* Bytes behind primary */
    int64_t lag_ms;             /* Time behind primary */

    /* Connection */
    eb_rpc_conn *conn;
    uint64_t last_contact;      /* Last successful contact */
    int reconnect_attempts;

    /* Statistics */
    uint64_t bytes_sent;
    uint64_t bytes_recv;
    uint64_t entries_sent;
    uint64_t entries_acked;
};

/* Replica group (for a shard) */
struct eb_replica_group {
    uint32_t shard_id;          /* Associated shard */
    char name[64];              /* Group name */

    /* Replicas */
    eb_replica replicas[EB_REPLICA_MAX_PER_GROUP];
    int replica_count;

    /* Primary */
    uint64_t primary_node;
    eb_replica_position primary_pos;

    /* Configuration */
    eb_replica_mode mode;
    int min_sync_replicas;      /* For semi-sync */
    int write_quorum;           /* Replicas needed for write */
    int read_quorum;            /* Replicas needed for read */

    /* Log buffer */
    eb_replica_log_entry *log_buffer;
    int log_count;
    int log_capacity;
    uint64_t log_base_lsn;      /* LSN of first entry in buffer */

    pthread_mutex_t mutex;
    pthread_cond_t cond;

    /* Statistics */
    uint64_t writes_total;
    uint64_t writes_sync;
    uint64_t writes_async;
    uint64_t failovers;
};

/* Replication manager configuration */
typedef struct eb_replica_mgr_config {
    eb_cluster *cluster;
    eb_rpc_client *rpc_client;

    /* Default settings */
    eb_replica_mode default_mode;
    int default_min_sync;
    int connect_timeout_ms;
    int request_timeout_ms;

    /* Lag thresholds */
    int64_t lag_warning_ms;     /* Warn if lag exceeds */
    int64_t lag_critical_ms;    /* Critical if lag exceeds */

    /* Failover */
    bool auto_failover;
    int failover_timeout_ms;

    /* Log buffer */
    int log_buffer_size;        /* Entries to buffer */

    /* Paths */
    char *data_dir;
} eb_replica_mgr_config;

/* Replication manager */
struct eb_replica_mgr {
    eb_replica_mgr_config config;

    /* Groups */
    eb_replica_group **groups;
    int group_count;
    int group_capacity;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_t replicator_thread;
    pthread_t monitor_thread;
    bool running;

    /* Statistics */
    uint64_t total_writes;
    uint64_t total_syncs;
    uint64_t total_failovers;
};

/* Write result */
typedef struct eb_replica_write_result {
    bool success;
    int synced_replicas;        /* How many replicas synced */
    int failed_replicas;        /* How many failed */
    uint64_t lsn;               /* Assigned LSN */
    uint64_t latency_us;        /* Replication latency */
} eb_replica_write_result;

/* ============================================================================
 * Replication Manager API
 * ============================================================================ */

/* Create/destroy replication manager */
eb_replica_mgr *eb_replica_mgr_create(eb_replica_mgr_config *config);
void eb_replica_mgr_destroy(eb_replica_mgr *mgr);

/* Start/stop replication manager */
int eb_replica_mgr_start(eb_replica_mgr *mgr);
int eb_replica_mgr_stop(eb_replica_mgr *mgr);

/* ============================================================================
 * Replica Group API
 * ============================================================================ */

/* Create replica group for shard */
int eb_replica_group_create(eb_replica_mgr *mgr, uint32_t shard_id,
                            const char *name, eb_replica_mode mode);

/* Destroy replica group */
int eb_replica_group_destroy(eb_replica_mgr *mgr, uint32_t shard_id);

/* Get replica group */
eb_replica_group *eb_replica_group_get(eb_replica_mgr *mgr, uint32_t shard_id);

/* Configure replica group */
int eb_replica_group_set_mode(eb_replica_group *group, eb_replica_mode mode);
int eb_replica_group_set_quorum(eb_replica_group *group, int write_quorum,
                                 int read_quorum);

/* ============================================================================
 * Replica Management API
 * ============================================================================ */

/* Add replica to group */
int eb_replica_add(eb_replica_mgr *mgr, uint32_t shard_id,
                   uint64_t node_id, const char *addr, uint16_t port,
                   eb_replica_role role);

/* Remove replica from group */
int eb_replica_remove(eb_replica_mgr *mgr, uint32_t shard_id,
                      uint64_t node_id);

/* Get replica */
eb_replica *eb_replica_get(eb_replica_group *group, uint64_t node_id);

/* Get all replicas in group */
int eb_replica_get_all(eb_replica_group *group, eb_replica **replicas,
                       int *count);

/* ============================================================================
 * Replication Operations API
 * ============================================================================ */

/* Replicate write to group */
int eb_replica_write(eb_replica_mgr *mgr, uint32_t shard_id,
                     eb_replica_log_entry *entry,
                     eb_replica_write_result *result);

/* Wait for replication to reach position */
int eb_replica_wait_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                         uint64_t lsn, int timeout_ms);

/* Get current replication position */
int eb_replica_get_position(eb_replica_mgr *mgr, uint32_t shard_id,
                            eb_replica_position *pos);

/* ============================================================================
 * Primary/Failover API
 * ============================================================================ */

/* Set node as primary */
int eb_replica_set_primary(eb_replica_mgr *mgr, uint32_t shard_id,
                           uint64_t node_id);

/* Get current primary */
uint64_t eb_replica_get_primary(eb_replica_mgr *mgr, uint32_t shard_id);

/* Trigger manual failover */
int eb_replica_failover(eb_replica_mgr *mgr, uint32_t shard_id,
                        uint64_t new_primary);

/* Check if failover is needed */
bool eb_replica_needs_failover(eb_replica_mgr *mgr, uint32_t shard_id);

/* ============================================================================
 * Lag Monitoring API
 * ============================================================================ */

/* Get replica lag */
int eb_replica_get_lag(eb_replica_mgr *mgr, uint32_t shard_id,
                       uint64_t node_id, int64_t *lag_bytes, int64_t *lag_ms);

/* Get group lag summary */
typedef struct eb_replica_lag_summary {
    int64_t max_lag_bytes;
    int64_t max_lag_ms;
    int64_t avg_lag_ms;
    int replicas_synced;
    int replicas_lagging;
    int replicas_critical;
} eb_replica_lag_summary;

int eb_replica_get_lag_summary(eb_replica_mgr *mgr, uint32_t shard_id,
                               eb_replica_lag_summary *summary);

/* ============================================================================
 * Read Routing API
 * ============================================================================ */

/* Get best replica for read */
int eb_replica_get_read_node(eb_replica_mgr *mgr, uint32_t shard_id,
                             bool require_sync, uint64_t *node_id);

/* Check if replica is suitable for read */
bool eb_replica_can_read(eb_replica_mgr *mgr, uint32_t shard_id,
                         uint64_t node_id, int64_t max_lag_ms);

/* ============================================================================
 * Initial Sync API
 * ============================================================================ */

/* Start initial sync for new replica */
int eb_replica_start_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                          uint64_t node_id);

/* Check sync progress */
typedef struct eb_replica_sync_progress {
    uint64_t total_bytes;
    uint64_t synced_bytes;
    double percent_complete;
    int64_t eta_ms;
    bool completed;
} eb_replica_sync_progress;

int eb_replica_get_sync_progress(eb_replica_mgr *mgr, uint32_t shard_id,
                                 uint64_t node_id,
                                 eb_replica_sync_progress *progress);

/* Cancel ongoing sync */
int eb_replica_cancel_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                           uint64_t node_id);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_replica_mode_name(eb_replica_mode mode);
const char *eb_replica_state_name(eb_replica_state state);
const char *eb_replica_role_name(eb_replica_role role);

#endif /* EBLITE_DISTRIBUTED_REPLICA_H */
