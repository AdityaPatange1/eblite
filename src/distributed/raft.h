/*
 * EBLite - Raft Consensus Protocol
 *
 * Implementation of the Raft consensus algorithm for:
 * - Leader election
 * - Log replication
 * - Membership changes
 * - Snapshot and log compaction
 */

#ifndef EBLITE_DISTRIBUTED_RAFT_H
#define EBLITE_DISTRIBUTED_RAFT_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_raft eb_raft;
typedef struct eb_raft_log eb_raft_log;
typedef struct eb_raft_node eb_raft_node;

/* Maximum nodes in cluster */
#define EB_RAFT_MAX_NODES   7

/* Node states */
typedef enum eb_raft_state {
    RAFT_FOLLOWER,
    RAFT_CANDIDATE,
    RAFT_LEADER,
} eb_raft_state;

/* Log entry types */
typedef enum eb_raft_entry_type {
    RAFT_ENTRY_COMMAND,         /* Normal command */
    RAFT_ENTRY_CONFIG,          /* Configuration change */
    RAFT_ENTRY_NOOP,            /* No-op (for new leader) */
} eb_raft_entry_type;

/* Log entry */
typedef struct eb_raft_entry {
    uint64_t index;             /* Log index */
    uint64_t term;              /* Term when created */
    eb_raft_entry_type type;

    /* Entry data */
    uint8_t *data;
    size_t data_len;

    /* For config changes */
    uint64_t node_id;
    char node_addr[64];
    bool adding;                /* true = add, false = remove */
} eb_raft_entry;

/* Raft log */
struct eb_raft_log {
    eb_raft_entry *entries;
    size_t count;
    size_t capacity;

    /* Indices */
    uint64_t first_index;       /* First entry index */
    uint64_t last_index;        /* Last entry index */

    /* Persistence */
    int log_fd;
    char *log_path;
};

/* Peer node */
struct eb_raft_node {
    uint64_t id;                /* Node ID */
    char addr[64];              /* Address (host:port) */

    /* Replication state (leader only) */
    uint64_t next_index;        /* Next log index to send */
    uint64_t match_index;       /* Highest replicated index */

    /* Connection state */
    int sock;
    bool connected;
    uint64_t last_contact;      /* Last successful contact */

    /* Voting */
    bool voted_for_me;
};

/* Snapshot */
typedef struct eb_raft_snapshot {
    uint64_t last_index;        /* Last included index */
    uint64_t last_term;         /* Last included term */

    /* Snapshot data */
    uint8_t *data;
    size_t data_len;

    /* Configuration at snapshot */
    eb_raft_node nodes[EB_RAFT_MAX_NODES];
    int node_count;
} eb_raft_snapshot;

/* Raft callbacks */
typedef struct eb_raft_callbacks {
    /* Apply committed entry to state machine */
    int (*apply)(void *ctx, eb_raft_entry *entry);

    /* Create snapshot of state machine */
    int (*snapshot)(void *ctx, eb_raft_snapshot *snapshot);

    /* Restore state machine from snapshot */
    int (*restore)(void *ctx, eb_raft_snapshot *snapshot);

    /* Send RPC to peer */
    int (*send)(void *ctx, uint64_t node_id, uint8_t *data, size_t len);

    /* Log persistence */
    int (*persist_log)(void *ctx, eb_raft_entry *entries, int count);
    int (*persist_state)(void *ctx, uint64_t term, uint64_t voted_for);
} eb_raft_callbacks;

/* Raft configuration */
typedef struct eb_raft_config {
    uint64_t node_id;           /* This node's ID */
    char node_addr[64];         /* This node's address */

    /* Timeouts (milliseconds) */
    int election_timeout_min;   /* Min election timeout */
    int election_timeout_max;   /* Max election timeout */
    int heartbeat_interval;     /* Leader heartbeat interval */
    int request_timeout;        /* RPC request timeout */

    /* Thresholds */
    int max_entries_per_rpc;    /* Max entries in AppendEntries */
    int snapshot_threshold;     /* Entries before snapshot */
    int max_inflight_entries;   /* Max in-flight entries */

    /* Paths */
    char *data_dir;
} eb_raft_config;

/* Raft instance */
struct eb_raft {
    /* Configuration */
    eb_raft_config config;
    eb_raft_callbacks callbacks;
    void *callback_ctx;

    /* Persistent state */
    uint64_t current_term;      /* Current term */
    uint64_t voted_for;         /* Candidate voted for in current term */
    eb_raft_log log;            /* Log entries */

    /* Volatile state */
    eb_raft_state state;        /* Current state */
    uint64_t commit_index;      /* Highest committed index */
    uint64_t last_applied;      /* Highest applied index */

    /* Leader state */
    uint64_t leader_id;         /* Current leader ID (0 if none) */

    /* Cluster */
    eb_raft_node nodes[EB_RAFT_MAX_NODES];
    int node_count;

    /* Timing */
    uint64_t last_heartbeat;    /* Last heartbeat received */
    uint64_t election_timeout;  /* Current election timeout */

    /* Snapshot */
    eb_raft_snapshot *snapshot;
    bool snapshot_pending;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    pthread_t ticker_thread;
    bool running;

    /* Statistics */
    uint64_t entries_committed;
    uint64_t entries_applied;
    uint64_t elections_started;
    uint64_t elections_won;
};

/* ============================================================================
 * Raft API
 * ============================================================================ */

/* Create/destroy Raft instance */
eb_raft *eb_raft_create(eb_raft_config *config, eb_raft_callbacks *callbacks,
                         void *ctx);
void eb_raft_destroy(eb_raft *raft);

/* Start/stop Raft */
int eb_raft_start(eb_raft *raft);
int eb_raft_stop(eb_raft *raft);

/* Submit command to Raft */
int eb_raft_submit(eb_raft *raft, uint8_t *data, size_t len, uint64_t *index);

/* Cluster management */
int eb_raft_add_node(eb_raft *raft, uint64_t node_id, const char *addr);
int eb_raft_remove_node(eb_raft *raft, uint64_t node_id);
int eb_raft_bootstrap(eb_raft *raft);

/* State queries */
eb_raft_state eb_raft_get_state(eb_raft *raft);
uint64_t eb_raft_get_leader(eb_raft *raft);
uint64_t eb_raft_get_term(eb_raft *raft);
uint64_t eb_raft_get_commit_index(eb_raft *raft);
bool eb_raft_is_leader(eb_raft *raft);

/* Wait for leadership */
int eb_raft_wait_leader(eb_raft *raft, int timeout_ms);

/* Receive RPC from peer */
int eb_raft_receive(eb_raft *raft, uint64_t from_id, uint8_t *data, size_t len);

/* ============================================================================
 * RPC Messages
 * ============================================================================ */

/* Message types */
typedef enum eb_raft_msg_type {
    RAFT_MSG_VOTE_REQUEST,
    RAFT_MSG_VOTE_RESPONSE,
    RAFT_MSG_APPEND_REQUEST,
    RAFT_MSG_APPEND_RESPONSE,
    RAFT_MSG_INSTALL_SNAPSHOT,
    RAFT_MSG_SNAPSHOT_RESPONSE,
} eb_raft_msg_type;

/* RequestVote RPC */
typedef struct eb_raft_vote_request {
    uint64_t term;
    uint64_t candidate_id;
    uint64_t last_log_index;
    uint64_t last_log_term;
} eb_raft_vote_request;

typedef struct eb_raft_vote_response {
    uint64_t term;
    bool granted;
} eb_raft_vote_response;

/* AppendEntries RPC */
typedef struct eb_raft_append_request {
    uint64_t term;
    uint64_t leader_id;
    uint64_t prev_log_index;
    uint64_t prev_log_term;
    uint64_t leader_commit;

    eb_raft_entry *entries;
    int entry_count;
} eb_raft_append_request;

typedef struct eb_raft_append_response {
    uint64_t term;
    bool success;
    uint64_t match_index;       /* For optimization */
} eb_raft_append_response;

/* InstallSnapshot RPC */
typedef struct eb_raft_snapshot_request {
    uint64_t term;
    uint64_t leader_id;
    uint64_t last_index;
    uint64_t last_term;
    uint64_t offset;
    bool done;

    uint8_t *data;
    size_t data_len;
} eb_raft_snapshot_request;

typedef struct eb_raft_snapshot_response {
    uint64_t term;
} eb_raft_snapshot_response;

/* ============================================================================
 * Log Operations
 * ============================================================================ */

/* Log management */
int eb_raft_log_init(eb_raft_log *log, const char *path);
void eb_raft_log_destroy(eb_raft_log *log);

int eb_raft_log_append(eb_raft_log *log, eb_raft_entry *entry);
int eb_raft_log_truncate(eb_raft_log *log, uint64_t index);
eb_raft_entry *eb_raft_log_get(eb_raft_log *log, uint64_t index);

uint64_t eb_raft_log_first_index(eb_raft_log *log);
uint64_t eb_raft_log_last_index(eb_raft_log *log);
uint64_t eb_raft_log_last_term(eb_raft_log *log);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_raft_state_name(eb_raft_state state);
uint64_t eb_raft_now_ms(void);
int eb_raft_random_timeout(int min_ms, int max_ms);

/* Serialization */
size_t eb_raft_serialize_entry(eb_raft_entry *entry, uint8_t *buf, size_t buf_len);
int eb_raft_deserialize_entry(uint8_t *data, size_t len, eb_raft_entry *entry);

#endif /* EBLITE_DISTRIBUTED_RAFT_H */
