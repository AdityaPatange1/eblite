/*
 * EBLite - Replication Implementation
 */

#include "replica.h"
#include "../core/error.h"
#include "../core/memory.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>

/* ============================================================================
 * Utilities
 * ============================================================================ */

static uint64_t replica_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static uint64_t replica_now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

const char *eb_replica_mode_name(eb_replica_mode mode) {
    switch (mode) {
        case REPLICA_MODE_SYNC:      return "SYNC";
        case REPLICA_MODE_SEMI_SYNC: return "SEMI_SYNC";
        case REPLICA_MODE_ASYNC:     return "ASYNC";
        default:                     return "UNKNOWN";
    }
}

const char *eb_replica_state_name(eb_replica_state state) {
    switch (state) {
        case REPLICA_STATE_INIT:         return "INIT";
        case REPLICA_STATE_SYNCING:      return "SYNCING";
        case REPLICA_STATE_STREAMING:    return "STREAMING";
        case REPLICA_STATE_LAGGING:      return "LAGGING";
        case REPLICA_STATE_DISCONNECTED: return "DISCONNECTED";
        case REPLICA_STATE_FAILED:       return "FAILED";
        default:                         return "UNKNOWN";
    }
}

const char *eb_replica_role_name(eb_replica_role role) {
    switch (role) {
        case REPLICA_ROLE_PRIMARY: return "PRIMARY";
        case REPLICA_ROLE_REPLICA: return "REPLICA";
        case REPLICA_ROLE_WITNESS: return "WITNESS";
        default:                   return "UNKNOWN";
    }
}

/* Find group by shard ID */
static eb_replica_group *find_group(eb_replica_mgr *mgr, uint32_t shard_id) {
    for (int i = 0; i < mgr->group_count; i++) {
        if (mgr->groups[i]->shard_id == shard_id) {
            return mgr->groups[i];
        }
    }
    return NULL;
}

/* Find replica in group */
static eb_replica *find_replica(eb_replica_group *group, uint64_t node_id) {
    for (int i = 0; i < group->replica_count; i++) {
        if (group->replicas[i].node_id == node_id) {
            return &group->replicas[i];
        }
    }
    return NULL;
}

/* Connect to replica */
static int connect_replica(eb_replica_mgr *mgr, eb_replica *replica) {
    if (replica->conn && eb_rpc_conn_is_connected(replica->conn)) {
        return EB_OK;
    }

    if (!replica->conn) {
        replica->conn = eb_rpc_conn_create();
        if (!replica->conn) return EB_ERR_NOMEM;
    }

    int rc = eb_rpc_conn_connect(replica->conn, replica->addr, replica->port,
                                  mgr->config.connect_timeout_ms);
    if (rc == EB_OK) {
        replica->state = REPLICA_STATE_STREAMING;
        replica->reconnect_attempts = 0;
        replica->last_contact = replica_now_ms();
    } else {
        replica->reconnect_attempts++;
        if (replica->reconnect_attempts > 10) {
            replica->state = REPLICA_STATE_FAILED;
        } else {
            replica->state = REPLICA_STATE_DISCONNECTED;
        }
    }

    return rc;
}

/* Send log entry to replica */
static int send_entry_to_replica(eb_replica_mgr *mgr, eb_replica *replica,
                                 eb_replica_log_entry *entry) {
    if (replica->role == REPLICA_ROLE_WITNESS) {
        /* Witnesses only track position, don't receive data */
        replica->position.lsn = entry->lsn;
        replica->position.term = entry->term;
        replica->position.timestamp = entry->timestamp;
        replica->entries_acked++;
        return EB_OK;
    }

    if (replica->state != REPLICA_STATE_STREAMING &&
        replica->state != REPLICA_STATE_LAGGING) {
        return EB_ERR_IO;
    }

    /* Build replication message */
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_REPLICATE_REQ, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_REPLICATE_RESP, false);

    eb_rpc_write_uint64(request, entry->lsn);
    eb_rpc_write_uint64(request, entry->term);
    eb_rpc_write_uint64(request, entry->timestamp);
    eb_rpc_write_uint64(request, entry->txn_id);
    eb_rpc_write_uint8(request, entry->is_commit ? 1 : 0);
    eb_rpc_write_bytes(request, entry->data, entry->data_len);

    int rc = eb_rpc_conn_call(replica->conn, request, response,
                               mgr->config.request_timeout_ms);

    if (rc == EB_OK) {
        /* Update replica position */
        eb_rpc_reader reader;
        eb_rpc_reader_init(&reader, response->body, response->header.body_len);

        uint8_t status;
        eb_rpc_read_uint8(&reader, &status);

        if (status == 0) {
            replica->position.lsn = entry->lsn;
            replica->position.term = entry->term;
            replica->position.timestamp = entry->timestamp;
            replica->entries_acked++;
            replica->last_contact = replica_now_ms();
            replica->bytes_sent += entry->data_len;
        } else {
            rc = EB_ERR_IO;
        }
    } else {
        replica->state = REPLICA_STATE_DISCONNECTED;
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    return rc;
}

/* ============================================================================
 * Replicator Thread
 * ============================================================================ */

static void *replicator_thread_func(void *arg) {
    eb_replica_mgr *mgr = (eb_replica_mgr *)arg;

    while (mgr->running) {
        pthread_mutex_lock(&mgr->mutex);

        for (int g = 0; g < mgr->group_count; g++) {
            eb_replica_group *group = mgr->groups[g];
            pthread_mutex_lock(&group->mutex);

            /* Process buffered log entries */
            for (int e = 0; e < group->log_count; e++) {
                eb_replica_log_entry *entry = &group->log_buffer[e];

                /* Send to all replicas */
                for (int r = 0; r < group->replica_count; r++) {
                    eb_replica *replica = &group->replicas[r];
                    if (replica->role == REPLICA_ROLE_PRIMARY) continue;

                    if (replica->position.lsn < entry->lsn) {
                        if (connect_replica(mgr, replica) == EB_OK) {
                            send_entry_to_replica(mgr, replica, entry);
                        }
                    }
                }
            }

            pthread_mutex_unlock(&group->mutex);
        }

        pthread_mutex_unlock(&mgr->mutex);

        usleep(10000);  /* 10ms */
    }

    return NULL;
}

/* ============================================================================
 * Monitor Thread
 * ============================================================================ */

static void *monitor_thread_func(void *arg) {
    eb_replica_mgr *mgr = (eb_replica_mgr *)arg;

    while (mgr->running) {
        uint64_t now = replica_now_ms();

        pthread_mutex_lock(&mgr->mutex);

        for (int g = 0; g < mgr->group_count; g++) {
            eb_replica_group *group = mgr->groups[g];
            pthread_mutex_lock(&group->mutex);

            eb_replica *primary = find_replica(group, group->primary_node);

            for (int r = 0; r < group->replica_count; r++) {
                eb_replica *replica = &group->replicas[r];
                if (replica->role == REPLICA_ROLE_PRIMARY) continue;

                /* Calculate lag */
                if (primary) {
                    replica->lag_bytes = (int64_t)(primary->position.lsn -
                                                    replica->position.lsn);
                    replica->lag_ms = (int64_t)(primary->position.timestamp -
                                                replica->position.timestamp);
                }

                /* Update state based on lag */
                if (replica->state == REPLICA_STATE_STREAMING) {
                    if (replica->lag_ms > mgr->config.lag_critical_ms) {
                        replica->state = REPLICA_STATE_LAGGING;
                    }
                } else if (replica->state == REPLICA_STATE_LAGGING) {
                    if (replica->lag_ms < mgr->config.lag_warning_ms) {
                        replica->state = REPLICA_STATE_STREAMING;
                    }
                }

                /* Check for disconnected replicas */
                if (replica->state != REPLICA_STATE_DISCONNECTED &&
                    replica->state != REPLICA_STATE_FAILED) {
                    if (now - replica->last_contact > 30000) {
                        replica->state = REPLICA_STATE_DISCONNECTED;
                    }
                }
            }

            /* Check if failover is needed */
            if (mgr->config.auto_failover && primary) {
                if (primary->state == REPLICA_STATE_FAILED ||
                    (now - primary->last_contact > (uint64_t)mgr->config.failover_timeout_ms)) {
                    /* Find best replica for failover */
                    eb_replica *best = NULL;
                    for (int r = 0; r < group->replica_count; r++) {
                        eb_replica *candidate = &group->replicas[r];
                        if (candidate->role != REPLICA_ROLE_REPLICA) continue;
                        if (candidate->state == REPLICA_STATE_FAILED) continue;

                        if (!best || candidate->position.lsn > best->position.lsn) {
                            best = candidate;
                        }
                    }

                    if (best) {
                        pthread_mutex_unlock(&group->mutex);
                        pthread_mutex_unlock(&mgr->mutex);
                        eb_replica_failover(mgr, group->shard_id, best->node_id);
                        pthread_mutex_lock(&mgr->mutex);
                        pthread_mutex_lock(&group->mutex);
                    }
                }
            }

            pthread_mutex_unlock(&group->mutex);
        }

        pthread_mutex_unlock(&mgr->mutex);

        usleep(1000000);  /* 1 second */
    }

    return NULL;
}

/* ============================================================================
 * Replication Manager API
 * ============================================================================ */

eb_replica_mgr *eb_replica_mgr_create(eb_replica_mgr_config *config) {
    if (!config || !config->cluster) return NULL;

    eb_replica_mgr *mgr = calloc(1, sizeof(eb_replica_mgr));
    if (!mgr) return NULL;

    mgr->config = *config;

    /* Set defaults */
    if (mgr->config.connect_timeout_ms == 0) {
        mgr->config.connect_timeout_ms = 5000;
    }
    if (mgr->config.request_timeout_ms == 0) {
        mgr->config.request_timeout_ms = 5000;
    }
    if (mgr->config.lag_warning_ms == 0) {
        mgr->config.lag_warning_ms = 1000;
    }
    if (mgr->config.lag_critical_ms == 0) {
        mgr->config.lag_critical_ms = 10000;
    }
    if (mgr->config.failover_timeout_ms == 0) {
        mgr->config.failover_timeout_ms = 30000;
    }
    if (mgr->config.log_buffer_size == 0) {
        mgr->config.log_buffer_size = 10000;
    }

    /* Initialize groups array */
    mgr->group_capacity = 16;
    mgr->groups = calloc(mgr->group_capacity, sizeof(eb_replica_group *));
    if (!mgr->groups) {
        free(mgr);
        return NULL;
    }

    pthread_mutex_init(&mgr->mutex, NULL);

    return mgr;
}

void eb_replica_mgr_destroy(eb_replica_mgr *mgr) {
    if (!mgr) return;

    eb_replica_mgr_stop(mgr);

    /* Free groups */
    for (int i = 0; i < mgr->group_count; i++) {
        eb_replica_group *group = mgr->groups[i];
        if (group) {
            /* Free replica connections */
            for (int j = 0; j < group->replica_count; j++) {
                if (group->replicas[j].conn) {
                    eb_rpc_conn_destroy(group->replicas[j].conn);
                }
            }

            /* Free log buffer */
            for (int j = 0; j < group->log_count; j++) {
                free(group->log_buffer[j].data);
            }
            free(group->log_buffer);

            pthread_mutex_destroy(&group->mutex);
            pthread_cond_destroy(&group->cond);
            free(group);
        }
    }
    free(mgr->groups);

    pthread_mutex_destroy(&mgr->mutex);
    free(mgr);
}

int eb_replica_mgr_start(eb_replica_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;

    mgr->running = true;

    /* Start replicator thread */
    pthread_create(&mgr->replicator_thread, NULL, replicator_thread_func, mgr);

    /* Start monitor thread */
    pthread_create(&mgr->monitor_thread, NULL, monitor_thread_func, mgr);

    return EB_OK;
}

int eb_replica_mgr_stop(eb_replica_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;
    if (!mgr->running) return EB_OK;

    mgr->running = false;

    pthread_join(mgr->replicator_thread, NULL);
    pthread_join(mgr->monitor_thread, NULL);

    return EB_OK;
}

/* ============================================================================
 * Replica Group API
 * ============================================================================ */

int eb_replica_group_create(eb_replica_mgr *mgr, uint32_t shard_id,
                            const char *name, eb_replica_mode mode) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    /* Check if group exists */
    if (find_group(mgr, shard_id)) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_EXISTS;
    }

    /* Grow array if needed */
    if (mgr->group_count >= mgr->group_capacity) {
        int new_cap = mgr->group_capacity * 2;
        eb_replica_group **new_groups = realloc(mgr->groups,
                                                 new_cap * sizeof(eb_replica_group *));
        if (!new_groups) {
            pthread_mutex_unlock(&mgr->mutex);
            return EB_ERR_NOMEM;
        }
        mgr->groups = new_groups;
        mgr->group_capacity = new_cap;
    }

    /* Create group */
    eb_replica_group *group = calloc(1, sizeof(eb_replica_group));
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    group->shard_id = shard_id;
    if (name) {
        snprintf(group->name, sizeof(group->name), "%s", name);
    } else {
        snprintf(group->name, sizeof(group->name), "shard_%u", shard_id);
    }
    group->mode = mode;

    /* Set default quorum */
    group->write_quorum = 1;
    group->read_quorum = 1;
    group->min_sync_replicas = 1;

    /* Allocate log buffer */
    group->log_capacity = mgr->config.log_buffer_size;
    group->log_buffer = calloc(group->log_capacity, sizeof(eb_replica_log_entry));
    if (!group->log_buffer) {
        free(group);
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    pthread_mutex_init(&group->mutex, NULL);
    pthread_cond_init(&group->cond, NULL);

    mgr->groups[mgr->group_count++] = group;

    pthread_mutex_unlock(&mgr->mutex);
    return EB_OK;
}

int eb_replica_group_destroy(eb_replica_mgr *mgr, uint32_t shard_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    for (int i = 0; i < mgr->group_count; i++) {
        if (mgr->groups[i]->shard_id == shard_id) {
            eb_replica_group *group = mgr->groups[i];

            /* Free replica connections */
            for (int j = 0; j < group->replica_count; j++) {
                if (group->replicas[j].conn) {
                    eb_rpc_conn_destroy(group->replicas[j].conn);
                }
            }

            /* Free log buffer */
            for (int j = 0; j < group->log_count; j++) {
                free(group->log_buffer[j].data);
            }
            free(group->log_buffer);

            pthread_mutex_destroy(&group->mutex);
            pthread_cond_destroy(&group->cond);
            free(group);

            /* Move last to this slot */
            mgr->groups[i] = mgr->groups[--mgr->group_count];

            pthread_mutex_unlock(&mgr->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&mgr->mutex);
    return EB_ERR_NOTFOUND;
}

eb_replica_group *eb_replica_group_get(eb_replica_mgr *mgr, uint32_t shard_id) {
    if (!mgr) return NULL;

    pthread_mutex_lock(&mgr->mutex);
    eb_replica_group *group = find_group(mgr, shard_id);
    pthread_mutex_unlock(&mgr->mutex);

    return group;
}

int eb_replica_group_set_mode(eb_replica_group *group, eb_replica_mode mode) {
    if (!group) return EB_ERR_INVALID;

    pthread_mutex_lock(&group->mutex);
    group->mode = mode;
    pthread_mutex_unlock(&group->mutex);

    return EB_OK;
}

int eb_replica_group_set_quorum(eb_replica_group *group, int write_quorum,
                                 int read_quorum) {
    if (!group) return EB_ERR_INVALID;
    if (write_quorum < 1 || read_quorum < 1) return EB_ERR_INVALID;

    pthread_mutex_lock(&group->mutex);
    group->write_quorum = write_quorum;
    group->read_quorum = read_quorum;
    pthread_mutex_unlock(&group->mutex);

    return EB_OK;
}

/* ============================================================================
 * Replica Management API
 * ============================================================================ */

int eb_replica_add(eb_replica_mgr *mgr, uint32_t shard_id,
                   uint64_t node_id, const char *addr, uint16_t port,
                   eb_replica_role role) {
    if (!mgr || !addr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    /* Check if already exists */
    if (find_replica(group, node_id)) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_EXISTS;
    }

    /* Check capacity */
    if (group->replica_count >= EB_REPLICA_MAX_PER_GROUP) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_FULL;
    }

    /* Add replica */
    eb_replica *replica = &group->replicas[group->replica_count++];
    memset(replica, 0, sizeof(eb_replica));

    replica->node_id = node_id;
    snprintf(replica->addr, sizeof(replica->addr), "%s", addr);
    replica->port = port;
    replica->role = role;
    replica->state = REPLICA_STATE_INIT;

    if (role == REPLICA_ROLE_PRIMARY) {
        group->primary_node = node_id;
    }

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

int eb_replica_remove(eb_replica_mgr *mgr, uint32_t shard_id,
                      uint64_t node_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    for (int i = 0; i < group->replica_count; i++) {
        if (group->replicas[i].node_id == node_id) {
            /* Cannot remove primary */
            if (group->replicas[i].role == REPLICA_ROLE_PRIMARY) {
                pthread_mutex_unlock(&group->mutex);
                return EB_ERR_INVALID;
            }

            /* Destroy connection */
            if (group->replicas[i].conn) {
                eb_rpc_conn_destroy(group->replicas[i].conn);
            }

            /* Move last to this slot */
            group->replicas[i] = group->replicas[--group->replica_count];

            pthread_mutex_unlock(&group->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&group->mutex);
    return EB_ERR_NOTFOUND;
}

eb_replica *eb_replica_get(eb_replica_group *group, uint64_t node_id) {
    if (!group) return NULL;
    return find_replica(group, node_id);
}

int eb_replica_get_all(eb_replica_group *group, eb_replica **replicas,
                       int *count) {
    if (!group || !replicas || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&group->mutex);

    *replicas = malloc(group->replica_count * sizeof(eb_replica));
    if (!*replicas) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOMEM;
    }

    memcpy(*replicas, group->replicas, group->replica_count * sizeof(eb_replica));
    *count = group->replica_count;

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

/* ============================================================================
 * Replication Operations API
 * ============================================================================ */

int eb_replica_write(eb_replica_mgr *mgr, uint32_t shard_id,
                     eb_replica_log_entry *entry,
                     eb_replica_write_result *result) {
    if (!mgr || !entry || !result) return EB_ERR_INVALID;

    memset(result, 0, sizeof(eb_replica_write_result));
    uint64_t start = replica_now_us();

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    /* Add to log buffer */
    if (group->log_count >= group->log_capacity) {
        /* Compact: remove old entries */
        int keep = group->log_capacity / 2;
        for (int i = 0; i < keep; i++) {
            free(group->log_buffer[i].data);
        }
        memmove(group->log_buffer, &group->log_buffer[keep],
                keep * sizeof(eb_replica_log_entry));
        group->log_count = keep;
    }

    /* Copy entry to buffer */
    eb_replica_log_entry *buf_entry = &group->log_buffer[group->log_count++];
    *buf_entry = *entry;
    if (entry->data && entry->data_len > 0) {
        buf_entry->data = malloc(entry->data_len);
        if (buf_entry->data) {
            memcpy(buf_entry->data, entry->data, entry->data_len);
        }
    }

    /* Update primary position */
    group->primary_pos.lsn = entry->lsn;
    group->primary_pos.term = entry->term;
    group->primary_pos.timestamp = entry->timestamp;
    group->writes_total++;

    /* Replicate based on mode */
    int synced = 0;
    int failed = 0;

    if (group->mode == REPLICA_MODE_SYNC ||
        group->mode == REPLICA_MODE_SEMI_SYNC) {
        /* Synchronous: wait for acknowledgment */
        for (int i = 0; i < group->replica_count; i++) {
            eb_replica *replica = &group->replicas[i];
            if (replica->role == REPLICA_ROLE_PRIMARY) continue;

            if (connect_replica(mgr, replica) == EB_OK) {
                if (send_entry_to_replica(mgr, replica, entry) == EB_OK) {
                    synced++;
                } else {
                    failed++;
                }
            } else {
                failed++;
            }

            /* For semi-sync, stop once we have enough */
            if (group->mode == REPLICA_MODE_SEMI_SYNC &&
                synced >= group->min_sync_replicas) {
                break;
            }
        }
        group->writes_sync++;
    } else {
        /* Async: replicator thread will handle it */
        group->writes_async++;
        pthread_cond_signal(&group->cond);
    }

    result->lsn = entry->lsn;
    result->synced_replicas = synced;
    result->failed_replicas = failed;
    result->latency_us = replica_now_us() - start;

    /* Check if write succeeded */
    if (group->mode == REPLICA_MODE_SYNC) {
        result->success = (failed == 0);
    } else if (group->mode == REPLICA_MODE_SEMI_SYNC) {
        result->success = (synced >= group->min_sync_replicas);
    } else {
        result->success = true;
    }

    mgr->total_writes++;
    if (synced > 0) mgr->total_syncs++;

    pthread_mutex_unlock(&group->mutex);
    return result->success ? EB_OK : EB_ERR_IO;
}

int eb_replica_wait_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                         uint64_t lsn, int timeout_ms) {
    if (!mgr) return EB_ERR_INVALID;

    uint64_t start = replica_now_ms();

    while (true) {
        pthread_mutex_lock(&mgr->mutex);

        eb_replica_group *group = find_group(mgr, shard_id);
        if (!group) {
            pthread_mutex_unlock(&mgr->mutex);
            return EB_ERR_NOTFOUND;
        }

        pthread_mutex_lock(&group->mutex);
        pthread_mutex_unlock(&mgr->mutex);

        /* Check if all replicas have reached the LSN */
        bool all_synced = true;
        for (int i = 0; i < group->replica_count; i++) {
            eb_replica *replica = &group->replicas[i];
            if (replica->role == REPLICA_ROLE_PRIMARY) continue;

            if (replica->position.lsn < lsn) {
                all_synced = false;
                break;
            }
        }

        pthread_mutex_unlock(&group->mutex);

        if (all_synced) {
            return EB_OK;
        }

        if (timeout_ms > 0 && (int)(replica_now_ms() - start) >= timeout_ms) {
            return EB_ERR_TIMEOUT;
        }

        usleep(10000);  /* 10ms */
    }
}

int eb_replica_get_position(eb_replica_mgr *mgr, uint32_t shard_id,
                            eb_replica_position *pos) {
    if (!mgr || !pos) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    *pos = group->primary_pos;

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

/* ============================================================================
 * Primary/Failover API
 * ============================================================================ */

int eb_replica_set_primary(eb_replica_mgr *mgr, uint32_t shard_id,
                           uint64_t node_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *new_primary = find_replica(group, node_id);
    if (!new_primary) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOTFOUND;
    }

    /* Demote current primary */
    eb_replica *old_primary = find_replica(group, group->primary_node);
    if (old_primary) {
        old_primary->role = REPLICA_ROLE_REPLICA;
    }

    /* Promote new primary */
    new_primary->role = REPLICA_ROLE_PRIMARY;
    group->primary_node = node_id;

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

uint64_t eb_replica_get_primary(eb_replica_mgr *mgr, uint32_t shard_id) {
    if (!mgr) return 0;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return 0;
    }

    uint64_t primary = group->primary_node;

    pthread_mutex_unlock(&mgr->mutex);
    return primary;
}

int eb_replica_failover(eb_replica_mgr *mgr, uint32_t shard_id,
                        uint64_t new_primary) {
    if (!mgr) return EB_ERR_INVALID;

    int rc = eb_replica_set_primary(mgr, shard_id, new_primary);
    if (rc == EB_OK) {
        pthread_mutex_lock(&mgr->mutex);
        mgr->total_failovers++;
        eb_replica_group *group = find_group(mgr, shard_id);
        if (group) {
            group->failovers++;
        }
        pthread_mutex_unlock(&mgr->mutex);
    }

    return rc;
}

bool eb_replica_needs_failover(eb_replica_mgr *mgr, uint32_t shard_id) {
    if (!mgr) return false;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return false;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *primary = find_replica(group, group->primary_node);
    bool needs = !primary ||
                 primary->state == REPLICA_STATE_FAILED ||
                 primary->state == REPLICA_STATE_DISCONNECTED;

    pthread_mutex_unlock(&group->mutex);
    return needs;
}

/* ============================================================================
 * Lag Monitoring API
 * ============================================================================ */

int eb_replica_get_lag(eb_replica_mgr *mgr, uint32_t shard_id,
                       uint64_t node_id, int64_t *lag_bytes, int64_t *lag_ms) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *replica = find_replica(group, node_id);
    if (!replica) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (lag_bytes) *lag_bytes = replica->lag_bytes;
    if (lag_ms) *lag_ms = replica->lag_ms;

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

int eb_replica_get_lag_summary(eb_replica_mgr *mgr, uint32_t shard_id,
                               eb_replica_lag_summary *summary) {
    if (!mgr || !summary) return EB_ERR_INVALID;

    memset(summary, 0, sizeof(eb_replica_lag_summary));

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    int64_t total_lag = 0;
    int count = 0;

    for (int i = 0; i < group->replica_count; i++) {
        eb_replica *replica = &group->replicas[i];
        if (replica->role == REPLICA_ROLE_PRIMARY) continue;

        if (replica->lag_bytes > summary->max_lag_bytes) {
            summary->max_lag_bytes = replica->lag_bytes;
        }
        if (replica->lag_ms > summary->max_lag_ms) {
            summary->max_lag_ms = replica->lag_ms;
        }

        total_lag += replica->lag_ms;
        count++;

        if (replica->lag_ms < mgr->config.lag_warning_ms) {
            summary->replicas_synced++;
        } else if (replica->lag_ms < mgr->config.lag_critical_ms) {
            summary->replicas_lagging++;
        } else {
            summary->replicas_critical++;
        }
    }

    if (count > 0) {
        summary->avg_lag_ms = total_lag / count;
    }

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

/* ============================================================================
 * Read Routing API
 * ============================================================================ */

int eb_replica_get_read_node(eb_replica_mgr *mgr, uint32_t shard_id,
                             bool require_sync, uint64_t *node_id) {
    if (!mgr || !node_id) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    if (require_sync) {
        /* Must read from primary */
        *node_id = group->primary_node;
        pthread_mutex_unlock(&group->mutex);
        return EB_OK;
    }

    /* Find replica with lowest lag */
    eb_replica *best = NULL;
    for (int i = 0; i < group->replica_count; i++) {
        eb_replica *replica = &group->replicas[i];
        if (replica->state != REPLICA_STATE_STREAMING &&
            replica->state != REPLICA_STATE_LAGGING) {
            continue;
        }

        if (!best || replica->lag_ms < best->lag_ms) {
            best = replica;
        }
    }

    if (best) {
        *node_id = best->node_id;
    } else {
        *node_id = group->primary_node;
    }

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

bool eb_replica_can_read(eb_replica_mgr *mgr, uint32_t shard_id,
                         uint64_t node_id, int64_t max_lag_ms) {
    if (!mgr) return false;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return false;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *replica = find_replica(group, node_id);
    if (!replica) {
        pthread_mutex_unlock(&group->mutex);
        return false;
    }

    bool can_read = (replica->role == REPLICA_ROLE_PRIMARY) ||
                    (replica->state == REPLICA_STATE_STREAMING &&
                     replica->lag_ms <= max_lag_ms);

    pthread_mutex_unlock(&group->mutex);
    return can_read;
}

/* ============================================================================
 * Initial Sync API
 * ============================================================================ */

int eb_replica_start_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                          uint64_t node_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *replica = find_replica(group, node_id);
    if (!replica) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOTFOUND;
    }

    replica->state = REPLICA_STATE_SYNCING;

    /* TODO: Actually perform initial sync:
     * 1. Take snapshot of primary
     * 2. Stream snapshot to replica
     * 3. Apply log entries since snapshot
     * 4. Transition to streaming mode
     */

    /* For now, just mark as streaming */
    replica->state = REPLICA_STATE_STREAMING;

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

int eb_replica_get_sync_progress(eb_replica_mgr *mgr, uint32_t shard_id,
                                 uint64_t node_id,
                                 eb_replica_sync_progress *progress) {
    if (!mgr || !progress) return EB_ERR_INVALID;

    memset(progress, 0, sizeof(eb_replica_sync_progress));

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *replica = find_replica(group, node_id);
    if (!replica) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (replica->state != REPLICA_STATE_SYNCING) {
        progress->completed = true;
        progress->percent_complete = 100.0;
    }

    /* TODO: Track actual sync progress */

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}

int eb_replica_cancel_sync(eb_replica_mgr *mgr, uint32_t shard_id,
                           uint64_t node_id) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_replica_group *group = find_group(mgr, shard_id);
    if (!group) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_lock(&group->mutex);
    pthread_mutex_unlock(&mgr->mutex);

    eb_replica *replica = find_replica(group, node_id);
    if (!replica) {
        pthread_mutex_unlock(&group->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (replica->state == REPLICA_STATE_SYNCING) {
        replica->state = REPLICA_STATE_INIT;
    }

    pthread_mutex_unlock(&group->mutex);
    return EB_OK;
}
