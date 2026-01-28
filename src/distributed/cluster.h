/*
 * EBLite - Cluster Management
 *
 * Manages cluster membership, node discovery, and health monitoring:
 * - Node registration and discovery
 * - Gossip-based failure detection
 * - Cluster topology management
 * - Leader election coordination
 */

#ifndef EBLITE_DISTRIBUTED_CLUSTER_H
#define EBLITE_DISTRIBUTED_CLUSTER_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

#include "rpc.h"
#include "raft.h"

/* Forward declarations */
typedef struct eb_cluster eb_cluster;
typedef struct eb_cluster_node eb_cluster_node;

/* Maximum nodes in cluster */
#define EB_CLUSTER_MAX_NODES    64

/* Node states */
typedef enum eb_cluster_node_state {
    CLUSTER_NODE_UNKNOWN,       /* Node state unknown */
    CLUSTER_NODE_JOINING,       /* Node is joining */
    CLUSTER_NODE_ACTIVE,        /* Node is active and healthy */
    CLUSTER_NODE_SUSPECT,       /* Node suspected down */
    CLUSTER_NODE_DEAD,          /* Node confirmed dead */
    CLUSTER_NODE_LEAVING,       /* Node is leaving */
    CLUSTER_NODE_LEFT,          /* Node has left */
} eb_cluster_node_state;

/* Node roles */
typedef enum eb_cluster_node_role {
    CLUSTER_ROLE_NONE       = 0,
    CLUSTER_ROLE_STORAGE    = 1,    /* Can store data */
    CLUSTER_ROLE_COMPUTE    = 2,    /* Can execute queries */
    CLUSTER_ROLE_ROUTER     = 4,    /* Can route queries */
    CLUSTER_ROLE_LEADER     = 8,    /* Is cluster leader */
} eb_cluster_node_role;

/* Node information */
struct eb_cluster_node {
    uint64_t id;                    /* Unique node ID */
    char name[64];                  /* Human-readable name */
    char addr[64];                  /* Address (host:port) */
    uint16_t rpc_port;              /* RPC port */
    uint16_t raft_port;             /* Raft port */

    /* State */
    eb_cluster_node_state state;
    uint32_t roles;                 /* Bitmask of roles */

    /* Gossip info */
    uint64_t generation;            /* Incarnation number */
    uint64_t last_heartbeat;        /* Last heartbeat received */
    uint64_t last_gossip;           /* Last gossip received */
    int suspicion_count;            /* How many nodes suspect this one */

    /* Metrics */
    uint32_t load;                  /* Current load (0-100) */
    uint64_t storage_used;          /* Storage used (bytes) */
    uint64_t storage_total;         /* Total storage (bytes) */
    uint32_t connections;           /* Active connections */

    /* Shards owned by this node */
    uint32_t *shard_ids;
    int shard_count;
    int shard_capacity;
};

/* Gossip message */
typedef struct eb_gossip_msg {
    uint64_t from_id;               /* Sender node ID */
    uint64_t generation;            /* Sender generation */

    /* Node updates */
    struct {
        uint64_t node_id;
        eb_cluster_node_state state;
        uint64_t generation;
        uint32_t load;
    } updates[16];
    int update_count;
} eb_gossip_msg;

/* Cluster event types */
typedef enum eb_cluster_event_type {
    CLUSTER_EVENT_NODE_JOINED,
    CLUSTER_EVENT_NODE_LEFT,
    CLUSTER_EVENT_NODE_SUSPECT,
    CLUSTER_EVENT_NODE_DEAD,
    CLUSTER_EVENT_LEADER_CHANGED,
    CLUSTER_EVENT_TOPOLOGY_CHANGED,
} eb_cluster_event_type;

/* Cluster event */
typedef struct eb_cluster_event {
    eb_cluster_event_type type;
    uint64_t node_id;
    uint64_t new_leader_id;
    uint64_t timestamp;
} eb_cluster_event;

/* Cluster event callback */
typedef void (*eb_cluster_event_cb)(void *ctx, eb_cluster_event *event);

/* Cluster configuration */
typedef struct eb_cluster_config {
    uint64_t node_id;               /* This node's ID */
    char node_name[64];             /* This node's name */
    char node_addr[64];             /* This node's address */
    uint16_t rpc_port;              /* RPC port */
    uint16_t raft_port;             /* Raft port */
    uint32_t roles;                 /* This node's roles */

    /* Timing */
    int gossip_interval_ms;         /* Gossip interval */
    int heartbeat_interval_ms;      /* Heartbeat interval */
    int suspect_timeout_ms;         /* Time before suspecting node */
    int dead_timeout_ms;            /* Time before declaring dead */

    /* Seeds */
    char **seed_addrs;              /* Seed node addresses */
    int seed_count;

    /* Event callback */
    eb_cluster_event_cb event_cb;
    void *event_ctx;

    /* Paths */
    char *data_dir;                 /* Data directory */
} eb_cluster_config;

/* Cluster topology snapshot */
typedef struct eb_cluster_topology {
    eb_cluster_node *nodes;
    int node_count;
    uint64_t leader_id;
    uint64_t version;               /* Topology version */
} eb_cluster_topology;

/* Cluster instance */
struct eb_cluster {
    eb_cluster_config config;

    /* This node */
    eb_cluster_node self;

    /* Cluster nodes */
    eb_cluster_node nodes[EB_CLUSTER_MAX_NODES];
    int node_count;

    /* Leader */
    uint64_t leader_id;
    bool is_leader;

    /* Raft for leader election */
    eb_raft *raft;

    /* RPC for communication */
    eb_rpc_server *rpc_server;
    eb_rpc_client *rpc_client;

    /* Gossip state */
    uint64_t gossip_round;

    /* Topology version */
    uint64_t topology_version;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_t gossip_thread;
    pthread_t health_thread;
    bool running;

    /* Statistics */
    uint64_t gossip_sent;
    uint64_t gossip_recv;
    uint64_t heartbeats_sent;
    uint64_t heartbeats_recv;
};

/* ============================================================================
 * Cluster API
 * ============================================================================ */

/* Create/destroy cluster */
eb_cluster *eb_cluster_create(eb_cluster_config *config);
void eb_cluster_destroy(eb_cluster *cluster);

/* Start/stop cluster */
int eb_cluster_start(eb_cluster *cluster);
int eb_cluster_stop(eb_cluster *cluster);

/* Join cluster via seed nodes */
int eb_cluster_join(eb_cluster *cluster);

/* Leave cluster gracefully */
int eb_cluster_leave(eb_cluster *cluster);

/* Bootstrap new cluster (this node becomes leader) */
int eb_cluster_bootstrap(eb_cluster *cluster);

/* ============================================================================
 * Node Management
 * ============================================================================ */

/* Get node by ID */
eb_cluster_node *eb_cluster_get_node(eb_cluster *cluster, uint64_t node_id);

/* Get all nodes */
int eb_cluster_get_nodes(eb_cluster *cluster, eb_cluster_node **nodes,
                         int *count);

/* Get active nodes only */
int eb_cluster_get_active_nodes(eb_cluster *cluster, eb_cluster_node **nodes,
                                int *count);

/* Get nodes with specific role */
int eb_cluster_get_nodes_by_role(eb_cluster *cluster, eb_cluster_node_role role,
                                  eb_cluster_node **nodes, int *count);

/* Update node state */
int eb_cluster_update_node_state(eb_cluster *cluster, uint64_t node_id,
                                  eb_cluster_node_state state);

/* Update node metrics */
int eb_cluster_update_metrics(eb_cluster *cluster, uint32_t load,
                               uint64_t storage_used);

/* ============================================================================
 * Leader Election
 * ============================================================================ */

/* Get current leader */
uint64_t eb_cluster_get_leader(eb_cluster *cluster);

/* Check if this node is leader */
bool eb_cluster_is_leader(eb_cluster *cluster);

/* Wait for leader election */
int eb_cluster_wait_leader(eb_cluster *cluster, int timeout_ms);

/* Step down from leadership */
int eb_cluster_step_down(eb_cluster *cluster);

/* ============================================================================
 * Topology
 * ============================================================================ */

/* Get current topology */
eb_cluster_topology *eb_cluster_get_topology(eb_cluster *cluster);
void eb_cluster_topology_free(eb_cluster_topology *topo);

/* Get topology version */
uint64_t eb_cluster_get_topology_version(eb_cluster *cluster);

/* ============================================================================
 * Shard Assignment
 * ============================================================================ */

/* Assign shard to node */
int eb_cluster_assign_shard(eb_cluster *cluster, uint64_t node_id,
                            uint32_t shard_id);

/* Unassign shard from node */
int eb_cluster_unassign_shard(eb_cluster *cluster, uint64_t node_id,
                              uint32_t shard_id);

/* Get node for shard */
uint64_t eb_cluster_get_shard_node(eb_cluster *cluster, uint32_t shard_id);

/* Get all shards for node */
int eb_cluster_get_node_shards(eb_cluster *cluster, uint64_t node_id,
                               uint32_t **shard_ids, int *count);

/* ============================================================================
 * Health Monitoring
 * ============================================================================ */

/* Manually mark node as suspect */
int eb_cluster_suspect_node(eb_cluster *cluster, uint64_t node_id);

/* Refute suspicion (this node is alive) */
int eb_cluster_refute_suspect(eb_cluster *cluster);

/* Get cluster health summary */
typedef struct eb_cluster_health {
    int total_nodes;
    int active_nodes;
    int suspect_nodes;
    int dead_nodes;
    bool has_leader;
    bool is_healthy;
} eb_cluster_health;

int eb_cluster_get_health(eb_cluster *cluster, eb_cluster_health *health);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_cluster_node_state_name(eb_cluster_node_state state);
const char *eb_cluster_event_type_name(eb_cluster_event_type type);

/* Generate unique node ID from address */
uint64_t eb_cluster_generate_node_id(const char *addr);

#endif /* EBLITE_DISTRIBUTED_CLUSTER_H */
