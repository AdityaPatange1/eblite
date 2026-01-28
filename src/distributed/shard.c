/*
 * EBLite - Sharding Implementation
 */

#include "shard.h"
#include "../core/error.h"
#include "../core/memory.h"
#include "../core/hash.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>

/* ============================================================================
 * Utilities
 * ============================================================================ */

static uint64_t shard_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

const char *eb_shard_state_name(eb_shard_state state) {
    switch (state) {
        case SHARD_STATE_CREATING:   return "CREATING";
        case SHARD_STATE_ACTIVE:     return "ACTIVE";
        case SHARD_STATE_MIGRATING:  return "MIGRATING";
        case SHARD_STATE_SPLITTING:  return "SPLITTING";
        case SHARD_STATE_MERGING:    return "MERGING";
        case SHARD_STATE_DROPPING:   return "DROPPING";
        case SHARD_STATE_INACTIVE:   return "INACTIVE";
        default:                     return "UNKNOWN";
    }
}

const char *eb_shard_strategy_name(eb_shard_strategy strategy) {
    switch (strategy) {
        case SHARD_STRATEGY_HASH:      return "HASH";
        case SHARD_STRATEGY_RANGE:     return "RANGE";
        case SHARD_STRATEGY_LIST:      return "LIST";
        case SHARD_STRATEGY_COMPOSITE: return "COMPOSITE";
        default:                       return "UNKNOWN";
    }
}

/* Hash functions using FNV-1a for consistent distribution */
uint64_t eb_shard_hash_int(int64_t key) {
    return eb_hash_fnv1a(&key, sizeof(key));
}

uint64_t eb_shard_hash_str(const char *key) {
    if (!key) return 0;
    return eb_hash_fnv1a(key, strlen(key));
}

uint64_t eb_shard_hash_bytes(const uint8_t *data, size_t len) {
    if (!data || len == 0) return 0;
    return eb_hash_fnv1a(data, len);
}

/* Compare function for hash ring sorting */
static int compare_ring_entries(const void *a, const void *b) {
    uint64_t ha = ((const struct { uint64_t hash; uint32_t shard_id; } *)a)->hash;
    uint64_t hb = ((const struct { uint64_t hash; uint32_t shard_id; } *)b)->hash;
    if (ha < hb) return -1;
    if (ha > hb) return 1;
    return 0;
}

/* Build consistent hash ring for a table */
static int build_hash_ring(eb_shard_table *table) {
    /* Free old ring */
    free(table->hash_ring);

    /* Calculate ring size (vnodes per shard) */
    int ring_size = table->shard_count * EB_SHARD_VNODES;
    table->hash_ring = calloc(ring_size, sizeof(*table->hash_ring));
    if (!table->hash_ring) return EB_ERR_NOMEM;

    /* Add vnodes for each shard */
    int idx = 0;
    for (int i = 0; i < table->shard_count; i++) {
        eb_shard *shard = &table->shards[i];
        if (shard->state != SHARD_STATE_ACTIVE) continue;

        for (int v = 0; v < EB_SHARD_VNODES; v++) {
            /* Generate hash for this vnode */
            char vnode_key[128];
            snprintf(vnode_key, sizeof(vnode_key), "%s:%u:%d",
                     table->name, shard->id, v);

            table->hash_ring[idx].hash = eb_shard_hash_str(vnode_key);
            table->hash_ring[idx].shard_id = shard->id;
            idx++;
        }
    }

    table->ring_size = idx;

    /* Sort ring by hash */
    qsort(table->hash_ring, table->ring_size, sizeof(*table->hash_ring),
          compare_ring_entries);

    return EB_OK;
}

/* Find shard in hash ring for given hash */
static uint32_t find_shard_in_ring(eb_shard_table *table, uint64_t hash) {
    if (table->ring_size == 0) return 0;

    /* Binary search for first entry >= hash */
    int lo = 0, hi = table->ring_size - 1;

    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (table->hash_ring[mid].hash < hash) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    /* If hash is greater than all entries, wrap to first */
    if (table->hash_ring[lo].hash < hash) {
        lo = 0;
    }

    return table->hash_ring[lo].shard_id;
}

/* Find shard by range for given key */
static uint32_t find_shard_by_range_int(eb_shard_table *table, int64_t key) {
    for (int i = 0; i < table->shard_count; i++) {
        eb_shard *shard = &table->shards[i];
        if (shard->state != SHARD_STATE_ACTIVE) continue;

        eb_shard_range *r = &shard->range;

        bool above_min = r->min_unbounded || key >= r->int_min;
        bool below_max = r->max_unbounded || key < r->int_max;

        if (above_min && below_max) {
            return shard->id;
        }
    }
    return 0;
}

static uint32_t find_shard_by_range_str(eb_shard_table *table, const char *key) {
    for (int i = 0; i < table->shard_count; i++) {
        eb_shard *shard = &table->shards[i];
        if (shard->state != SHARD_STATE_ACTIVE) continue;

        eb_shard_range *r = &shard->range;

        bool above_min = r->min_unbounded ||
                         (r->str_min && strcmp(key, r->str_min) >= 0);
        bool below_max = r->max_unbounded ||
                         (r->str_max && strcmp(key, r->str_max) < 0);

        if (above_min && below_max) {
            return shard->id;
        }
    }
    return 0;
}

/* Get shard by ID from table */
static eb_shard *get_shard(eb_shard_table *table, uint32_t shard_id) {
    for (int i = 0; i < table->shard_count; i++) {
        if (table->shards[i].id == shard_id) {
            return &table->shards[i];
        }
    }
    return NULL;
}

/* Find table by name */
static eb_shard_table *find_table(eb_shard_mgr *mgr, const char *name) {
    for (int i = 0; i < mgr->table_count; i++) {
        if (strcmp(mgr->tables[i]->name, name) == 0) {
            return mgr->tables[i];
        }
    }
    return NULL;
}

/* ============================================================================
 * Shard Manager API
 * ============================================================================ */

eb_shard_mgr *eb_shard_mgr_create(eb_shard_mgr_config *config) {
    if (!config || !config->cluster) return NULL;

    eb_shard_mgr *mgr = calloc(1, sizeof(eb_shard_mgr));
    if (!mgr) return NULL;

    mgr->config = *config;

    /* Set defaults */
    if (mgr->config.migration_batch_size == 0) {
        mgr->config.migration_batch_size = 1000;
    }
    if (mgr->config.migration_workers == 0) {
        mgr->config.migration_workers = 2;
    }
    if (mgr->config.rebalance_interval_ms == 0) {
        mgr->config.rebalance_interval_ms = 60000;
    }
    if (mgr->config.imbalance_threshold <= 0) {
        mgr->config.imbalance_threshold = 0.2;
    }

    /* Initialize tables array */
    mgr->table_capacity = 16;
    mgr->tables = calloc(mgr->table_capacity, sizeof(eb_shard_table *));
    if (!mgr->tables) {
        free(mgr);
        return NULL;
    }

    /* Initialize migrations array */
    mgr->migration_capacity = 16;
    mgr->migrations = calloc(mgr->migration_capacity, sizeof(eb_shard_migration));
    if (!mgr->migrations) {
        free(mgr->tables);
        free(mgr);
        return NULL;
    }

    pthread_mutex_init(&mgr->mutex, NULL);

    return mgr;
}

void eb_shard_mgr_destroy(eb_shard_mgr *mgr) {
    if (!mgr) return;

    eb_shard_mgr_stop(mgr);

    /* Free tables */
    for (int i = 0; i < mgr->table_count; i++) {
        eb_shard_table *table = mgr->tables[i];
        if (table) {
            /* Free shards */
            for (int j = 0; j < table->shard_count; j++) {
                free(table->shards[j].replica_nodes);
                if (table->shards[j].range.key_type == SHARD_KEY_STRING) {
                    free(table->shards[j].range.str_min);
                    free(table->shards[j].range.str_max);
                }
            }
            free(table->shards);
            free(table->hash_ring);
            pthread_mutex_destroy(&table->mutex);
            free(table);
        }
    }
    free(mgr->tables);
    free(mgr->migrations);
    pthread_mutex_destroy(&mgr->mutex);
    free(mgr);
}

/* Rebalance thread */
static void *rebalance_thread_func(void *arg) {
    eb_shard_mgr *mgr = (eb_shard_mgr *)arg;

    while (mgr->running) {
        if (mgr->config.auto_rebalance) {
            pthread_mutex_lock(&mgr->mutex);
            for (int i = 0; i < mgr->table_count; i++) {
                if (!eb_shard_is_balanced(mgr, mgr->tables[i]->name,
                                          mgr->config.imbalance_threshold)) {
                    pthread_mutex_unlock(&mgr->mutex);
                    eb_shard_rebalance(mgr, mgr->tables[i]->name);
                    pthread_mutex_lock(&mgr->mutex);
                }
            }
            pthread_mutex_unlock(&mgr->mutex);
        }

        usleep(mgr->config.rebalance_interval_ms * 1000);
    }

    return NULL;
}

int eb_shard_mgr_start(eb_shard_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;

    mgr->running = true;

    /* Start rebalance thread if auto-rebalancing is enabled */
    if (mgr->config.auto_rebalance) {
        pthread_create(&mgr->rebalance_thread, NULL, rebalance_thread_func, mgr);
    }

    return EB_OK;
}

int eb_shard_mgr_stop(eb_shard_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;
    if (!mgr->running) return EB_OK;

    mgr->running = false;

    if (mgr->config.auto_rebalance) {
        pthread_join(mgr->rebalance_thread, NULL);
    }

    return EB_OK;
}

/* ============================================================================
 * Table Sharding API
 * ============================================================================ */

int eb_shard_create_table(eb_shard_mgr *mgr, eb_shard_table_config *config) {
    if (!mgr || !config || !config->table_name[0]) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    /* Check if table already exists */
    if (find_table(mgr, config->table_name)) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_EXISTS;
    }

    /* Grow table array if needed */
    if (mgr->table_count >= mgr->table_capacity) {
        int new_cap = mgr->table_capacity * 2;
        eb_shard_table **new_tables = realloc(mgr->tables,
                                               new_cap * sizeof(eb_shard_table *));
        if (!new_tables) {
            pthread_mutex_unlock(&mgr->mutex);
            return EB_ERR_NOMEM;
        }
        mgr->tables = new_tables;
        mgr->table_capacity = new_cap;
    }

    /* Create table */
    eb_shard_table *table = calloc(1, sizeof(eb_shard_table));
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    snprintf(table->name, sizeof(table->name), "%s", config->table_name);
    table->config = *config;
    pthread_mutex_init(&table->mutex, NULL);

    /* Initialize shards */
    int initial = config->initial_shards > 0 ? config->initial_shards : 4;
    table->shard_capacity = initial * 2;
    table->shards = calloc(table->shard_capacity, sizeof(eb_shard));
    if (!table->shards) {
        pthread_mutex_destroy(&table->mutex);
        free(table);
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    /* Get available nodes */
    eb_cluster_node *nodes = NULL;
    int node_count = 0;
    eb_cluster_get_active_nodes(mgr->config.cluster, &nodes, &node_count);

    if (node_count == 0) {
        /* Use self as the only node */
        node_count = 1;
    }

    uint64_t now = shard_now_ms();

    /* Create initial shards based on strategy */
    if (config->strategy == SHARD_STRATEGY_RANGE && config->ranges) {
        /* Use provided ranges */
        for (int i = 0; i < config->range_count && i < initial; i++) {
            eb_shard *shard = &table->shards[table->shard_count++];
            shard->id = i + 1;
            snprintf(shard->name, sizeof(shard->name), "%s_shard_%d",
                     config->table_name, shard->id);
            shard->state = SHARD_STATE_ACTIVE;
            shard->strategy = SHARD_STRATEGY_RANGE;
            shard->range = config->ranges[i];
            shard->primary_node = nodes ? nodes[i % node_count].id : 1;
            shard->created_at = now;
            shard->updated_at = now;
        }
    } else {
        /* Create hash-based shards with even hash space distribution */
        uint64_t hash_step = UINT64_MAX / initial;

        for (int i = 0; i < initial; i++) {
            eb_shard *shard = &table->shards[table->shard_count++];
            shard->id = i + 1;
            snprintf(shard->name, sizeof(shard->name), "%s_shard_%d",
                     config->table_name, shard->id);
            shard->state = SHARD_STATE_ACTIVE;
            shard->strategy = SHARD_STRATEGY_HASH;
            shard->hash_start = i * hash_step;
            shard->hash_end = (i == initial - 1) ? UINT64_MAX : (i + 1) * hash_step;
            shard->primary_node = nodes ? nodes[i % node_count].id : 1;
            shard->created_at = now;
            shard->updated_at = now;
        }

        /* Build consistent hash ring */
        build_hash_ring(table);
    }

    free(nodes);

    /* Add to manager */
    mgr->tables[mgr->table_count++] = table;

    pthread_mutex_unlock(&mgr->mutex);
    return EB_OK;
}

int eb_shard_drop_table(eb_shard_mgr *mgr, const char *table_name) {
    if (!mgr || !table_name) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    for (int i = 0; i < mgr->table_count; i++) {
        if (strcmp(mgr->tables[i]->name, table_name) == 0) {
            eb_shard_table *table = mgr->tables[i];

            /* Free shards */
            for (int j = 0; j < table->shard_count; j++) {
                free(table->shards[j].replica_nodes);
            }
            free(table->shards);
            free(table->hash_ring);
            pthread_mutex_destroy(&table->mutex);
            free(table);

            /* Move last table to this slot */
            mgr->tables[i] = mgr->tables[--mgr->table_count];

            pthread_mutex_unlock(&mgr->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&mgr->mutex);
    return EB_ERR_NOTFOUND;
}

eb_shard_table *eb_shard_get_table(eb_shard_mgr *mgr, const char *table_name) {
    if (!mgr || !table_name) return NULL;

    pthread_mutex_lock(&mgr->mutex);
    eb_shard_table *table = find_table(mgr, table_name);
    pthread_mutex_unlock(&mgr->mutex);

    return table;
}

/* ============================================================================
 * Shard Routing API
 * ============================================================================ */

static int do_lookup(eb_shard_mgr *mgr, eb_shard_table *table,
                     uint32_t shard_id, eb_shard_lookup *result) {
    eb_shard *shard = get_shard(table, shard_id);
    if (!shard) return EB_ERR_NOTFOUND;

    result->shard_id = shard->id;
    result->primary_node = shard->primary_node;
    result->state = shard->state;

    if (shard->replica_count > 0) {
        result->replica_nodes = malloc(shard->replica_count * sizeof(uint64_t));
        if (result->replica_nodes) {
            memcpy(result->replica_nodes, shard->replica_nodes,
                   shard->replica_count * sizeof(uint64_t));
            result->replica_count = shard->replica_count;
        }
    }

    mgr->lookups++;
    return EB_OK;
}

int eb_shard_lookup_int(eb_shard_mgr *mgr, const char *table_name,
                        int64_t key, eb_shard_lookup *result) {
    if (!mgr || !table_name || !result) return EB_ERR_INVALID;

    memset(result, 0, sizeof(eb_shard_lookup));

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    uint32_t shard_id;
    if (table->config.strategy == SHARD_STRATEGY_RANGE) {
        shard_id = find_shard_by_range_int(table, key);
    } else {
        uint64_t hash = eb_shard_hash_int(key);
        shard_id = find_shard_in_ring(table, hash);
    }

    int rc = do_lookup(mgr, table, shard_id, result);

    pthread_mutex_unlock(&table->mutex);
    return rc;
}

int eb_shard_lookup_str(eb_shard_mgr *mgr, const char *table_name,
                        const char *key, eb_shard_lookup *result) {
    if (!mgr || !table_name || !key || !result) return EB_ERR_INVALID;

    memset(result, 0, sizeof(eb_shard_lookup));

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    uint32_t shard_id;
    if (table->config.strategy == SHARD_STRATEGY_RANGE) {
        shard_id = find_shard_by_range_str(table, key);
    } else {
        uint64_t hash = eb_shard_hash_str(key);
        shard_id = find_shard_in_ring(table, hash);
    }

    int rc = do_lookup(mgr, table, shard_id, result);

    pthread_mutex_unlock(&table->mutex);
    return rc;
}

int eb_shard_lookup_bytes(eb_shard_mgr *mgr, const char *table_name,
                          const uint8_t *key, size_t key_len,
                          eb_shard_lookup *result) {
    if (!mgr || !table_name || !key || !result) return EB_ERR_INVALID;

    memset(result, 0, sizeof(eb_shard_lookup));

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    uint64_t hash = eb_shard_hash_bytes(key, key_len);
    uint32_t shard_id = find_shard_in_ring(table, hash);

    int rc = do_lookup(mgr, table, shard_id, result);

    pthread_mutex_unlock(&table->mutex);
    return rc;
}

int eb_shard_get_all(eb_shard_mgr *mgr, const char *table_name,
                     eb_shard **shards, int *count) {
    if (!mgr || !table_name || !shards || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    *shards = malloc(table->shard_count * sizeof(eb_shard));
    if (!*shards) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_NOMEM;
    }

    memcpy(*shards, table->shards, table->shard_count * sizeof(eb_shard));
    *count = table->shard_count;

    pthread_mutex_unlock(&table->mutex);
    return EB_OK;
}

eb_shard *eb_shard_get_by_id(eb_shard_mgr *mgr, const char *table_name,
                             uint32_t shard_id) {
    if (!mgr || !table_name) return NULL;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return NULL;
    }

    eb_shard *shard = get_shard(table, shard_id);

    pthread_mutex_unlock(&mgr->mutex);
    return shard;
}

/* ============================================================================
 * Shard Operations API
 * ============================================================================ */

int eb_shard_split(eb_shard_mgr *mgr, const char *table_name,
                   uint32_t shard_id) {
    if (!mgr || !table_name) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_shard *shard = get_shard(table, shard_id);
    if (!shard) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (shard->state != SHARD_STATE_ACTIVE) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_INVALID;
    }

    /* Grow shard array if needed */
    if (table->shard_count >= table->shard_capacity) {
        int new_cap = table->shard_capacity * 2;
        eb_shard *new_shards = realloc(table->shards,
                                        new_cap * sizeof(eb_shard));
        if (!new_shards) {
            pthread_mutex_unlock(&table->mutex);
            return EB_ERR_NOMEM;
        }
        table->shards = new_shards;
        table->shard_capacity = new_cap;

        /* Re-find shard pointer after realloc */
        shard = get_shard(table, shard_id);
    }

    /* Mark as splitting */
    shard->state = SHARD_STATE_SPLITTING;

    /* Create new shard */
    uint32_t new_id = 0;
    for (int i = 0; i < table->shard_count; i++) {
        if (table->shards[i].id > new_id) {
            new_id = table->shards[i].id;
        }
    }
    new_id++;

    eb_shard *new_shard = &table->shards[table->shard_count++];
    memset(new_shard, 0, sizeof(eb_shard));
    new_shard->id = new_id;
    snprintf(new_shard->name, sizeof(new_shard->name), "%s_shard_%d",
             table_name, new_id);
    new_shard->state = SHARD_STATE_CREATING;
    new_shard->strategy = shard->strategy;
    new_shard->primary_node = shard->primary_node;
    new_shard->created_at = shard_now_ms();

    if (shard->strategy == SHARD_STRATEGY_RANGE) {
        /* Split range in half */
        if (shard->range.key_type == SHARD_KEY_INT) {
            int64_t mid = (shard->range.int_min + shard->range.int_max) / 2;
            new_shard->range.key_type = SHARD_KEY_INT;
            new_shard->range.int_min = mid;
            new_shard->range.int_max = shard->range.int_max;
            new_shard->range.max_unbounded = shard->range.max_unbounded;
            shard->range.int_max = mid;
            shard->range.max_unbounded = false;
        }
    } else {
        /* Split hash range */
        uint64_t mid = shard->hash_start + (shard->hash_end - shard->hash_start) / 2;
        new_shard->hash_start = mid;
        new_shard->hash_end = shard->hash_end;
        shard->hash_end = mid;
    }

    /* Mark both as active */
    shard->state = SHARD_STATE_ACTIVE;
    new_shard->state = SHARD_STATE_ACTIVE;

    /* Rebuild hash ring if needed */
    if (shard->strategy == SHARD_STRATEGY_HASH) {
        build_hash_ring(table);
    }

    table->version++;

    pthread_mutex_unlock(&table->mutex);

    /* TODO: Actually migrate data for the split */

    return EB_OK;
}

int eb_shard_merge(eb_shard_mgr *mgr, const char *table_name,
                   uint32_t shard1_id, uint32_t shard2_id) {
    if (!mgr || !table_name) return EB_ERR_INVALID;
    if (shard1_id == shard2_id) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_shard *shard1 = get_shard(table, shard1_id);
    eb_shard *shard2 = get_shard(table, shard2_id);

    if (!shard1 || !shard2) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (shard1->state != SHARD_STATE_ACTIVE ||
        shard2->state != SHARD_STATE_ACTIVE) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_INVALID;
    }

    /* Mark as merging */
    shard1->state = SHARD_STATE_MERGING;
    shard2->state = SHARD_STATE_MERGING;
    shard1->target_shard = shard2_id;
    shard2->target_shard = shard1_id;

    /* Expand shard1's range to include shard2 */
    if (shard1->strategy == SHARD_STRATEGY_RANGE) {
        if (shard1->range.key_type == SHARD_KEY_INT) {
            if (shard2->range.int_min < shard1->range.int_min) {
                shard1->range.int_min = shard2->range.int_min;
                shard1->range.min_unbounded = shard2->range.min_unbounded;
            }
            if (shard2->range.int_max > shard1->range.int_max) {
                shard1->range.int_max = shard2->range.int_max;
                shard1->range.max_unbounded = shard2->range.max_unbounded;
            }
        }
    } else {
        /* Merge hash ranges */
        if (shard2->hash_start < shard1->hash_start) {
            shard1->hash_start = shard2->hash_start;
        }
        if (shard2->hash_end > shard1->hash_end) {
            shard1->hash_end = shard2->hash_end;
        }
    }

    /* Remove shard2 */
    for (int i = 0; i < table->shard_count; i++) {
        if (table->shards[i].id == shard2_id) {
            free(table->shards[i].replica_nodes);
            table->shards[i] = table->shards[--table->shard_count];
            break;
        }
    }

    shard1->state = SHARD_STATE_ACTIVE;

    /* Rebuild hash ring if needed */
    if (shard1->strategy == SHARD_STRATEGY_HASH) {
        build_hash_ring(table);
    }

    table->version++;

    pthread_mutex_unlock(&table->mutex);

    /* TODO: Actually migrate data for the merge */

    return EB_OK;
}

int eb_shard_migrate(eb_shard_mgr *mgr, const char *table_name,
                     uint32_t shard_id, uint64_t target_node) {
    if (!mgr || !table_name) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);

    eb_shard *shard = get_shard(table, shard_id);
    if (!shard) {
        pthread_mutex_unlock(&table->mutex);
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (shard->state != SHARD_STATE_ACTIVE) {
        pthread_mutex_unlock(&table->mutex);
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_INVALID;
    }

    /* Already on target node? */
    if (shard->primary_node == target_node) {
        pthread_mutex_unlock(&table->mutex);
        pthread_mutex_unlock(&mgr->mutex);
        return EB_OK;
    }

    /* Create migration entry */
    if (mgr->migration_count >= mgr->migration_capacity) {
        int new_cap = mgr->migration_capacity * 2;
        eb_shard_migration *new_migs = realloc(mgr->migrations,
                                                new_cap * sizeof(eb_shard_migration));
        if (!new_migs) {
            pthread_mutex_unlock(&table->mutex);
            pthread_mutex_unlock(&mgr->mutex);
            return EB_ERR_NOMEM;
        }
        mgr->migrations = new_migs;
        mgr->migration_capacity = new_cap;
    }

    eb_shard_migration *mig = &mgr->migrations[mgr->migration_count++];
    memset(mig, 0, sizeof(eb_shard_migration));
    mig->shard_id = shard_id;
    mig->source_node = shard->primary_node;
    mig->target_node = target_node;
    mig->total_rows = shard->row_count;
    mig->started_at = shard_now_ms();

    /* Mark shard as migrating */
    shard->state = SHARD_STATE_MIGRATING;
    shard->target_node = target_node;

    mgr->migrations_started++;

    pthread_mutex_unlock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    /* TODO: Actually perform migration in background thread */

    /* For now, just complete it immediately */
    pthread_mutex_lock(&mgr->mutex);
    pthread_mutex_lock(&table->mutex);

    shard = get_shard(table, shard_id);
    if (shard) {
        shard->primary_node = target_node;
        shard->state = SHARD_STATE_ACTIVE;
        shard->target_node = 0;
    }

    mig->completed = true;
    mig->completed_at = shard_now_ms();
    mig->migrated_rows = mig->total_rows;
    mgr->migrations_completed++;

    table->version++;

    pthread_mutex_unlock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    return EB_OK;
}

int eb_shard_rebalance(eb_shard_mgr *mgr, const char *table_name) {
    if (!mgr || !table_name) return EB_ERR_INVALID;

    /* Get distribution */
    eb_shard_distribution *dist = NULL;
    int dist_count = 0;

    int rc = eb_shard_get_distribution(mgr, table_name, &dist, &dist_count);
    if (rc != EB_OK) return rc;

    if (dist_count < 2) {
        free(dist);
        return EB_OK;
    }

    /* Find nodes with most and least shards */
    int max_idx = 0, min_idx = 0;
    for (int i = 1; i < dist_count; i++) {
        if (dist[i].shard_count > dist[max_idx].shard_count) max_idx = i;
        if (dist[i].shard_count < dist[min_idx].shard_count) min_idx = i;
    }

    /* Calculate if rebalancing is needed */
    int diff = dist[max_idx].shard_count - dist[min_idx].shard_count;
    if (diff <= 1) {
        free(dist);
        return EB_OK;  /* Already balanced */
    }

    /* Move one shard from max to min */
    pthread_mutex_lock(&mgr->mutex);
    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        free(dist);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    /* Find a shard on max_node to move */
    for (int i = 0; i < table->shard_count; i++) {
        if (table->shards[i].primary_node == dist[max_idx].node_id &&
            table->shards[i].state == SHARD_STATE_ACTIVE) {
            pthread_mutex_unlock(&table->mutex);
            eb_shard_migrate(mgr, table_name, table->shards[i].id,
                             dist[min_idx].node_id);
            free(dist);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&table->mutex);
    free(dist);
    return EB_OK;
}

/* ============================================================================
 * Shard Statistics API
 * ============================================================================ */

int eb_shard_update_stats(eb_shard_mgr *mgr, const char *table_name,
                          uint32_t shard_id, uint64_t row_count,
                          uint64_t size_bytes) {
    if (!mgr || !table_name) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_shard *shard = get_shard(table, shard_id);
    if (!shard) {
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_NOTFOUND;
    }

    shard->row_count = row_count;
    shard->size_bytes = size_bytes;
    shard->updated_at = shard_now_ms();

    /* Check if split/merge is needed */
    if (table->config.split_threshold > 0 &&
        size_bytes > table->config.split_threshold) {
        /* TODO: Trigger async split */
    }

    pthread_mutex_unlock(&table->mutex);
    return EB_OK;
}

int eb_shard_get_distribution(eb_shard_mgr *mgr, const char *table_name,
                              eb_shard_distribution **dist, int *count) {
    if (!mgr || !table_name || !dist || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_shard_table *table = find_table(mgr, table_name);
    if (!table) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&table->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    /* Count unique nodes */
    uint64_t *nodes = calloc(table->shard_count, sizeof(uint64_t));
    int node_count = 0;

    for (int i = 0; i < table->shard_count; i++) {
        uint64_t node = table->shards[i].primary_node;
        bool found = false;
        for (int j = 0; j < node_count; j++) {
            if (nodes[j] == node) {
                found = true;
                break;
            }
        }
        if (!found) {
            nodes[node_count++] = node;
        }
    }

    *dist = calloc(node_count, sizeof(eb_shard_distribution));
    if (!*dist) {
        free(nodes);
        pthread_mutex_unlock(&table->mutex);
        return EB_ERR_NOMEM;
    }

    /* Calculate distribution */
    for (int i = 0; i < node_count; i++) {
        (*dist)[i].node_id = nodes[i];
        for (int j = 0; j < table->shard_count; j++) {
            if (table->shards[j].primary_node == nodes[i]) {
                (*dist)[i].shard_count++;
                (*dist)[i].total_rows += table->shards[j].row_count;
                (*dist)[i].total_size += table->shards[j].size_bytes;
            }
        }
    }

    *count = node_count;
    free(nodes);
    pthread_mutex_unlock(&table->mutex);
    return EB_OK;
}

bool eb_shard_is_balanced(eb_shard_mgr *mgr, const char *table_name,
                          double threshold) {
    eb_shard_distribution *dist = NULL;
    int count = 0;

    if (eb_shard_get_distribution(mgr, table_name, &dist, &count) != EB_OK) {
        return true;
    }

    if (count < 2) {
        free(dist);
        return true;
    }

    /* Find min and max shard counts */
    int min_shards = dist[0].shard_count;
    int max_shards = dist[0].shard_count;

    for (int i = 1; i < count; i++) {
        if (dist[i].shard_count < min_shards) min_shards = dist[i].shard_count;
        if (dist[i].shard_count > max_shards) max_shards = dist[i].shard_count;
    }

    free(dist);

    if (max_shards == 0) return true;

    double imbalance = (double)(max_shards - min_shards) / max_shards;
    return imbalance <= threshold;
}

/* ============================================================================
 * Migration API
 * ============================================================================ */

int eb_shard_get_migrations(eb_shard_mgr *mgr, eb_shard_migration **migrations,
                            int *count) {
    if (!mgr || !migrations || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    if (mgr->migration_count == 0) {
        *migrations = NULL;
        *count = 0;
        pthread_mutex_unlock(&mgr->mutex);
        return EB_OK;
    }

    *migrations = malloc(mgr->migration_count * sizeof(eb_shard_migration));
    if (!*migrations) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    memcpy(*migrations, mgr->migrations,
           mgr->migration_count * sizeof(eb_shard_migration));
    *count = mgr->migration_count;

    pthread_mutex_unlock(&mgr->mutex);
    return EB_OK;
}

int eb_shard_cancel_migration(eb_shard_mgr *mgr, uint32_t shard_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    for (int i = 0; i < mgr->migration_count; i++) {
        if (mgr->migrations[i].shard_id == shard_id &&
            !mgr->migrations[i].completed) {
            mgr->migrations[i].failed = true;
            snprintf(mgr->migrations[i].error, sizeof(mgr->migrations[i].error),
                     "Cancelled by user");

            /* TODO: Rollback migration and restore shard state */

            pthread_mutex_unlock(&mgr->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&mgr->mutex);
    return EB_ERR_NOTFOUND;
}

int eb_shard_wait_migration(eb_shard_mgr *mgr, uint32_t shard_id,
                            int timeout_ms) {
    if (!mgr) return EB_ERR_INVALID;

    uint64_t start = shard_now_ms();

    while (true) {
        pthread_mutex_lock(&mgr->mutex);

        for (int i = 0; i < mgr->migration_count; i++) {
            if (mgr->migrations[i].shard_id == shard_id) {
                if (mgr->migrations[i].completed) {
                    bool failed = mgr->migrations[i].failed;
                    pthread_mutex_unlock(&mgr->mutex);
                    return failed ? EB_ERR_IO : EB_OK;
                }
                break;
            }
        }

        pthread_mutex_unlock(&mgr->mutex);

        if (timeout_ms > 0 && (int)(shard_now_ms() - start) >= timeout_ms) {
            return EB_ERR_TIMEOUT;
        }

        usleep(100000);  /* 100ms */
    }
}
