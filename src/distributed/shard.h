/*
 * EBLite - Sharding
 *
 * Data distribution across nodes using:
 * - Hash-based sharding (consistent hashing)
 * - Range-based sharding with split/merge
 * - Shard routing and metadata management
 * - Online resharding with minimal downtime
 */

#ifndef EBLITE_DISTRIBUTED_SHARD_H
#define EBLITE_DISTRIBUTED_SHARD_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

#include "cluster.h"
#include "rpc.h"

/* Forward declarations */
typedef struct eb_shard_mgr eb_shard_mgr;
typedef struct eb_shard eb_shard;
typedef struct eb_shard_range eb_shard_range;

/* Maximum shards per table */
#define EB_SHARD_MAX_SHARDS     256

/* Virtual nodes for consistent hashing */
#define EB_SHARD_VNODES         100

/* Shard states */
typedef enum eb_shard_state {
    SHARD_STATE_CREATING,       /* Being created */
    SHARD_STATE_ACTIVE,         /* Active and serving */
    SHARD_STATE_MIGRATING,      /* Being migrated to another node */
    SHARD_STATE_SPLITTING,      /* Being split into two shards */
    SHARD_STATE_MERGING,        /* Being merged with another shard */
    SHARD_STATE_DROPPING,       /* Being dropped */
    SHARD_STATE_INACTIVE,       /* Inactive (not serving) */
} eb_shard_state;

/* Sharding strategies */
typedef enum eb_shard_strategy {
    SHARD_STRATEGY_HASH,        /* Consistent hash on shard key */
    SHARD_STRATEGY_RANGE,       /* Range-based on shard key */
    SHARD_STRATEGY_LIST,        /* List of specific values */
    SHARD_STRATEGY_COMPOSITE,   /* Composite (hash + range) */
} eb_shard_strategy;

/* Shard key types */
typedef enum eb_shard_key_type {
    SHARD_KEY_INT,              /* Integer key */
    SHARD_KEY_STRING,           /* String key */
    SHARD_KEY_COMPOSITE,        /* Multiple columns */
} eb_shard_key_type;

/* Range boundary (for range sharding) */
struct eb_shard_range {
    /* Lower bound (inclusive) */
    union {
        int64_t int_min;
        char *str_min;
    };

    /* Upper bound (exclusive) */
    union {
        int64_t int_max;
        char *str_max;
    };

    eb_shard_key_type key_type;
    bool min_unbounded;         /* No lower bound */
    bool max_unbounded;         /* No upper bound */
};

/* Shard definition */
struct eb_shard {
    uint32_t id;                /* Unique shard ID */
    char name[64];              /* Shard name (table_shard_N) */

    eb_shard_state state;
    eb_shard_strategy strategy;

    /* Ownership */
    uint64_t primary_node;      /* Primary node ID */
    uint64_t *replica_nodes;    /* Replica node IDs */
    int replica_count;

    /* Range (for range sharding) */
    eb_shard_range range;

    /* Hash ring position (for hash sharding) */
    uint64_t hash_start;        /* Start of hash range */
    uint64_t hash_end;          /* End of hash range */

    /* Statistics */
    uint64_t row_count;         /* Approximate row count */
    uint64_t size_bytes;        /* Size in bytes */
    uint64_t reads;             /* Read operations */
    uint64_t writes;            /* Write operations */

    /* Migration state */
    uint32_t target_shard;      /* Target shard for split/merge */
    uint64_t target_node;       /* Target node for migration */
    uint64_t migrate_progress;  /* Rows migrated */

    /* Timestamps */
    uint64_t created_at;
    uint64_t updated_at;
};

/* Sharded table configuration */
typedef struct eb_shard_table_config {
    char table_name[64];        /* Table name */
    char shard_key[64];         /* Shard key column */
    eb_shard_key_type key_type;
    eb_shard_strategy strategy;

    /* For initial sharding */
    int initial_shards;         /* Number of initial shards */

    /* For range sharding */
    eb_shard_range *ranges;
    int range_count;

    /* Thresholds */
    uint64_t split_threshold;   /* Split when size exceeds this */
    uint64_t merge_threshold;   /* Merge when size below this */
    uint64_t max_rows;          /* Max rows before split */
} eb_shard_table_config;

/* Sharded table */
typedef struct eb_shard_table {
    char name[64];
    eb_shard_table_config config;

    eb_shard *shards;
    int shard_count;
    int shard_capacity;

    /* For consistent hashing */
    struct {
        uint64_t hash;
        uint32_t shard_id;
    } *hash_ring;
    int ring_size;

    pthread_mutex_t mutex;
    uint64_t version;           /* Version for cache invalidation */
} eb_shard_table;

/* Shard lookup result */
typedef struct eb_shard_lookup {
    uint32_t shard_id;
    uint64_t primary_node;
    uint64_t *replica_nodes;
    int replica_count;
    eb_shard_state state;
} eb_shard_lookup;

/* Migration task */
typedef struct eb_shard_migration {
    uint32_t shard_id;
    uint64_t source_node;
    uint64_t target_node;

    /* Progress */
    uint64_t total_rows;
    uint64_t migrated_rows;
    bool completed;
    bool failed;
    char error[256];

    /* Timing */
    uint64_t started_at;
    uint64_t completed_at;
} eb_shard_migration;

/* Shard manager configuration */
typedef struct eb_shard_mgr_config {
    eb_cluster *cluster;
    eb_rpc_client *rpc_client;

    /* Migration settings */
    int migration_batch_size;   /* Rows per batch */
    int migration_workers;      /* Concurrent migrations */
    int migration_throttle_ms;  /* Delay between batches */

    /* Rebalancing */
    bool auto_rebalance;        /* Enable auto-rebalancing */
    int rebalance_interval_ms;  /* Check interval */
    double imbalance_threshold; /* Trigger threshold (0.0-1.0) */
} eb_shard_mgr_config;

/* Shard manager */
struct eb_shard_mgr {
    eb_shard_mgr_config config;

    /* Tables */
    eb_shard_table **tables;
    int table_count;
    int table_capacity;

    /* Active migrations */
    eb_shard_migration *migrations;
    int migration_count;
    int migration_capacity;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_t rebalance_thread;
    bool running;

    /* Statistics */
    uint64_t lookups;
    uint64_t migrations_started;
    uint64_t migrations_completed;
};

/* ============================================================================
 * Shard Manager API
 * ============================================================================ */

/* Create/destroy shard manager */
eb_shard_mgr *eb_shard_mgr_create(eb_shard_mgr_config *config);
void eb_shard_mgr_destroy(eb_shard_mgr *mgr);

/* Start/stop shard manager */
int eb_shard_mgr_start(eb_shard_mgr *mgr);
int eb_shard_mgr_stop(eb_shard_mgr *mgr);

/* ============================================================================
 * Table Sharding API
 * ============================================================================ */

/* Create sharded table */
int eb_shard_create_table(eb_shard_mgr *mgr, eb_shard_table_config *config);

/* Drop sharded table */
int eb_shard_drop_table(eb_shard_mgr *mgr, const char *table_name);

/* Get sharded table */
eb_shard_table *eb_shard_get_table(eb_shard_mgr *mgr, const char *table_name);

/* ============================================================================
 * Shard Routing API
 * ============================================================================ */

/* Lookup shard for key (integer) */
int eb_shard_lookup_int(eb_shard_mgr *mgr, const char *table_name,
                        int64_t key, eb_shard_lookup *result);

/* Lookup shard for key (string) */
int eb_shard_lookup_str(eb_shard_mgr *mgr, const char *table_name,
                        const char *key, eb_shard_lookup *result);

/* Lookup shard for key (bytes) */
int eb_shard_lookup_bytes(eb_shard_mgr *mgr, const char *table_name,
                          const uint8_t *key, size_t key_len,
                          eb_shard_lookup *result);

/* Get all shards for table */
int eb_shard_get_all(eb_shard_mgr *mgr, const char *table_name,
                     eb_shard **shards, int *count);

/* Get shard by ID */
eb_shard *eb_shard_get_by_id(eb_shard_mgr *mgr, const char *table_name,
                             uint32_t shard_id);

/* ============================================================================
 * Shard Operations API
 * ============================================================================ */

/* Split shard into two */
int eb_shard_split(eb_shard_mgr *mgr, const char *table_name,
                   uint32_t shard_id);

/* Merge two adjacent shards */
int eb_shard_merge(eb_shard_mgr *mgr, const char *table_name,
                   uint32_t shard1_id, uint32_t shard2_id);

/* Migrate shard to another node */
int eb_shard_migrate(eb_shard_mgr *mgr, const char *table_name,
                     uint32_t shard_id, uint64_t target_node);

/* Rebalance shards across nodes */
int eb_shard_rebalance(eb_shard_mgr *mgr, const char *table_name);

/* ============================================================================
 * Shard Statistics API
 * ============================================================================ */

/* Update shard statistics */
int eb_shard_update_stats(eb_shard_mgr *mgr, const char *table_name,
                          uint32_t shard_id, uint64_t row_count,
                          uint64_t size_bytes);

/* Get shard distribution */
typedef struct eb_shard_distribution {
    uint64_t node_id;
    int shard_count;
    uint64_t total_rows;
    uint64_t total_size;
} eb_shard_distribution;

int eb_shard_get_distribution(eb_shard_mgr *mgr, const char *table_name,
                              eb_shard_distribution **dist, int *count);

/* Check if shards are balanced */
bool eb_shard_is_balanced(eb_shard_mgr *mgr, const char *table_name,
                          double threshold);

/* ============================================================================
 * Migration API
 * ============================================================================ */

/* Get active migrations */
int eb_shard_get_migrations(eb_shard_mgr *mgr, eb_shard_migration **migrations,
                            int *count);

/* Cancel migration */
int eb_shard_cancel_migration(eb_shard_mgr *mgr, uint32_t shard_id);

/* Wait for migration to complete */
int eb_shard_wait_migration(eb_shard_mgr *mgr, uint32_t shard_id,
                            int timeout_ms);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_shard_state_name(eb_shard_state state);
const char *eb_shard_strategy_name(eb_shard_strategy strategy);

/* Hash functions for sharding */
uint64_t eb_shard_hash_int(int64_t key);
uint64_t eb_shard_hash_str(const char *key);
uint64_t eb_shard_hash_bytes(const uint8_t *data, size_t len);

#endif /* EBLITE_DISTRIBUTED_SHARD_H */
