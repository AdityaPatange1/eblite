/*
 * EBLite - Distributed Transactions Implementation
 */

#include "dtxn.h"
#include "../core/error.h"
#include "../core/memory.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/time.h>

/* ============================================================================
 * Utilities
 * ============================================================================ */

static uint64_t dtxn_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static uint64_t dtxn_now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

const char *eb_dtxn_state_name(eb_dtxn_state state) {
    switch (state) {
        case DTXN_STATE_INIT:       return "INIT";
        case DTXN_STATE_ACTIVE:     return "ACTIVE";
        case DTXN_STATE_PREPARING:  return "PREPARING";
        case DTXN_STATE_PREPARED:   return "PREPARED";
        case DTXN_STATE_COMMITTING: return "COMMITTING";
        case DTXN_STATE_COMMITTED:  return "COMMITTED";
        case DTXN_STATE_ABORTING:   return "ABORTING";
        case DTXN_STATE_ABORTED:    return "ABORTED";
        case DTXN_STATE_FAILED:     return "FAILED";
        default:                    return "UNKNOWN";
    }
}

const char *eb_dtxn_participant_state_name(eb_dtxn_participant_state state) {
    switch (state) {
        case DTXN_PART_UNKNOWN:   return "UNKNOWN";
        case DTXN_PART_EXECUTING: return "EXECUTING";
        case DTXN_PART_PREPARED:  return "PREPARED";
        case DTXN_PART_COMMITTED: return "COMMITTED";
        case DTXN_PART_ABORTED:   return "ABORTED";
        case DTXN_PART_FAILED:    return "FAILED";
        default:                  return "UNKNOWN";
    }
}

uint64_t eb_dtxn_generate_id(eb_dtxn_mgr *mgr) {
    /* Generate ID: (node_id << 48) | (timestamp << 16) | sequence */
    uint64_t id = (mgr->config.node_id & 0xFFFF) << 48;
    id |= ((dtxn_now_ms() & 0xFFFFFFFF) << 16);

    pthread_mutex_lock(&mgr->mutex);
    id |= (mgr->next_txn_id++ & 0xFFFF);
    pthread_mutex_unlock(&mgr->mutex);

    return id;
}

/* Find transaction by ID */
static eb_dtxn *find_txn(eb_dtxn_mgr *mgr, uint64_t txn_id) {
    for (int i = 0; i < mgr->txn_count; i++) {
        if (mgr->txns[i]->id == txn_id) {
            return mgr->txns[i];
        }
    }
    return NULL;
}

/* Find or add participant */
static eb_dtxn_participant *get_or_add_participant(eb_dtxn *txn,
                                                    uint32_t shard_id,
                                                    uint64_t node_id) {
    /* Find existing */
    for (int i = 0; i < txn->participant_count; i++) {
        if (txn->participants[i].shard_id == shard_id) {
            return &txn->participants[i];
        }
    }

    /* Add new */
    if (txn->participant_count >= EB_DTXN_MAX_PARTICIPANTS) {
        return NULL;
    }

    eb_dtxn_participant *p = &txn->participants[txn->participant_count++];
    memset(p, 0, sizeof(eb_dtxn_participant));
    p->shard_id = shard_id;
    p->node_id = node_id;
    p->state = DTXN_PART_UNKNOWN;
    p->op_capacity = 8;
    p->ops = calloc(p->op_capacity, sizeof(eb_dtxn_op));

    return p;
}

/* Write transaction log entry */
static int log_txn(eb_dtxn_mgr *mgr, eb_dtxn *txn, const char *action) {
    if (mgr->log_fd < 0) return EB_OK;

    char buf[256];
    int len = snprintf(buf, sizeof(buf), "%llu|%s|%s|%llu\n",
                       (unsigned long long)txn->id,
                       action,
                       eb_dtxn_state_name(txn->state),
                       (unsigned long long)dtxn_now_ms());

    ssize_t written = write(mgr->log_fd, buf, len);
    if (written != len) return EB_ERR_IO;

    if (mgr->config.sync_log) {
        fsync(mgr->log_fd);
    }

    return EB_OK;
}

/* ============================================================================
 * RPC Handlers
 * ============================================================================ */

/* Handle prepare request from coordinator */
static int handle_prepare_rpc(void *ctx, eb_rpc_conn *conn,
                              eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_dtxn_mgr *mgr = (eb_dtxn_mgr *)ctx;
    (void)conn;

    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    eb_dtxn_prepare_req req;
    eb_rpc_read_uint64(&reader, &req.txn_id);
    eb_rpc_read_uint64(&reader, &req.coordinator_id);

    /* Read operations */
    uint32_t op_count;
    eb_rpc_read_uint32(&reader, &op_count);

    eb_dtxn_prepare_resp resp = {.txn_id = req.txn_id, .prepared = true};

    /* Execute operations locally */
    for (uint32_t i = 0; i < op_count; i++) {
        uint32_t data_len;
        eb_rpc_read_uint32(&reader, &data_len);

        /* TODO: Actually execute the operation */
        /* For now, just simulate success */
        reader.pos += data_len;  /* Skip data */
    }

    /* Write response */
    eb_rpc_write_uint64(response, resp.txn_id);
    eb_rpc_write_uint8(response, resp.prepared ? 1 : 0);
    eb_rpc_write_uint32(response, resp.error_code);
    eb_rpc_write_string(response, resp.error_msg);

    return EB_OK;
}

/* Handle commit/abort request from coordinator */
static int handle_decision_rpc(void *ctx, eb_rpc_conn *conn,
                               eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_dtxn_mgr *mgr = (eb_dtxn_mgr *)ctx;
    (void)conn;
    (void)mgr;

    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    eb_dtxn_decision_req req;
    eb_rpc_read_uint64(&reader, &req.txn_id);
    eb_rpc_read_uint64(&reader, &req.coordinator_id);

    uint8_t commit;
    eb_rpc_read_uint8(&reader, &commit);
    req.commit = (commit != 0);

    eb_dtxn_decision_resp resp = {
        .txn_id = req.txn_id,
        .success = true
    };

    /* TODO: Actually commit or abort the local transaction */

    /* Write response */
    eb_rpc_write_uint64(response, resp.txn_id);
    eb_rpc_write_uint8(response, resp.success ? 1 : 0);
    eb_rpc_write_uint32(response, resp.error_code);

    return EB_OK;
}

/* ============================================================================
 * Recovery Thread
 * ============================================================================ */

static void *recovery_thread_func(void *arg) {
    eb_dtxn_mgr *mgr = (eb_dtxn_mgr *)arg;

    while (mgr->running) {
        pthread_mutex_lock(&mgr->mutex);

        /* Check for transactions needing recovery */
        for (int i = 0; i < mgr->txn_count; i++) {
            eb_dtxn *txn = mgr->txns[i];
            pthread_mutex_lock(&txn->mutex);

            /* Check for participant failures */
            for (int p = 0; p < txn->participant_count; p++) {
                eb_dtxn_participant *part = &txn->participants[p];
                if (part->needs_recovery) {
                    /* Try to recover */
                    if (txn->state == DTXN_STATE_COMMITTING) {
                        /* Resend commit */
                        part->retry_count++;
                        /* TODO: Actually resend commit message */
                    } else if (txn->state == DTXN_STATE_ABORTING) {
                        /* Resend abort */
                        part->retry_count++;
                        /* TODO: Actually resend abort message */
                    }

                    /* Give up after too many retries */
                    if (part->retry_count > 10) {
                        part->state = DTXN_PART_FAILED;
                        part->needs_recovery = false;
                    }
                }
            }

            pthread_mutex_unlock(&txn->mutex);
        }

        pthread_mutex_unlock(&mgr->mutex);

        usleep(mgr->config.recovery_interval_ms * 1000);
    }

    return NULL;
}

/* ============================================================================
 * Timeout Thread
 * ============================================================================ */

static void *timeout_thread_func(void *arg) {
    eb_dtxn_mgr *mgr = (eb_dtxn_mgr *)arg;

    while (mgr->running) {
        uint64_t now = dtxn_now_ms();

        pthread_mutex_lock(&mgr->mutex);

        for (int i = 0; i < mgr->txn_count; i++) {
            eb_dtxn *txn = mgr->txns[i];
            pthread_mutex_lock(&txn->mutex);

            if (txn->state == DTXN_STATE_PREPARING ||
                txn->state == DTXN_STATE_COMMITTING) {
                /* Check for timeout */
                uint64_t elapsed = now - txn->started_at;
                if (elapsed > txn->timeout_ms) {
                    /* Transaction timed out */
                    if (txn->state == DTXN_STATE_PREPARING) {
                        /* Abort on prepare timeout */
                        txn->state = DTXN_STATE_ABORTING;
                    } else {
                        /* Mark participants for recovery on commit timeout */
                        for (int p = 0; p < txn->participant_count; p++) {
                            if (txn->participants[p].state != DTXN_PART_COMMITTED) {
                                txn->participants[p].needs_recovery = true;
                            }
                        }
                    }
                }
            }

            pthread_mutex_unlock(&txn->mutex);
        }

        pthread_mutex_unlock(&mgr->mutex);

        usleep(100000);  /* 100ms */
    }

    return NULL;
}

/* ============================================================================
 * Transaction Manager API
 * ============================================================================ */

eb_dtxn_mgr *eb_dtxn_mgr_create(eb_dtxn_mgr_config *config) {
    if (!config || !config->cluster || !config->rpc_client) return NULL;

    eb_dtxn_mgr *mgr = calloc(1, sizeof(eb_dtxn_mgr));
    if (!mgr) return NULL;

    mgr->config = *config;
    mgr->log_fd = -1;

    /* Set defaults */
    if (mgr->config.prepare_timeout_ms == 0) {
        mgr->config.prepare_timeout_ms = 10000;
    }
    if (mgr->config.commit_timeout_ms == 0) {
        mgr->config.commit_timeout_ms = 30000;
    }
    if (mgr->config.recovery_interval_ms == 0) {
        mgr->config.recovery_interval_ms = 5000;
    }
    if (mgr->config.max_concurrent_txns == 0) {
        mgr->config.max_concurrent_txns = 1000;
    }

    /* Initialize transactions array */
    mgr->txn_capacity = 64;
    mgr->txns = calloc(mgr->txn_capacity, sizeof(eb_dtxn *));
    if (!mgr->txns) {
        free(mgr);
        return NULL;
    }

    /* Open transaction log */
    if (config->log_path) {
        mgr->log_fd = open(config->log_path, O_CREAT | O_APPEND | O_WRONLY, 0644);
    }

    pthread_mutex_init(&mgr->mutex, NULL);

    return mgr;
}

void eb_dtxn_mgr_destroy(eb_dtxn_mgr *mgr) {
    if (!mgr) return;

    eb_dtxn_mgr_stop(mgr);

    /* Free transactions */
    for (int i = 0; i < mgr->txn_count; i++) {
        eb_dtxn *txn = mgr->txns[i];
        if (txn) {
            for (int p = 0; p < txn->participant_count; p++) {
                for (int o = 0; o < txn->participants[p].op_count; o++) {
                    free(txn->participants[p].ops[o].data);
                    free(txn->participants[p].ops[o].result_data);
                }
                free(txn->participants[p].ops);
            }
            pthread_mutex_destroy(&txn->mutex);
            pthread_cond_destroy(&txn->cond);
            free(txn);
        }
    }
    free(mgr->txns);

    if (mgr->log_fd >= 0) {
        close(mgr->log_fd);
    }

    if (mgr->rpc_server) {
        eb_rpc_server_destroy(mgr->rpc_server);
    }

    pthread_mutex_destroy(&mgr->mutex);
    free(mgr);
}

int eb_dtxn_mgr_start(eb_dtxn_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;

    mgr->running = true;

    /* Start recovery thread */
    pthread_create(&mgr->recovery_thread, NULL, recovery_thread_func, mgr);

    /* Start timeout thread */
    pthread_create(&mgr->timeout_thread, NULL, timeout_thread_func, mgr);

    return EB_OK;
}

int eb_dtxn_mgr_stop(eb_dtxn_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;
    if (!mgr->running) return EB_OK;

    mgr->running = false;

    pthread_join(mgr->recovery_thread, NULL);
    pthread_join(mgr->timeout_thread, NULL);

    return EB_OK;
}

/* ============================================================================
 * Transaction API
 * ============================================================================ */

eb_dtxn *eb_dtxn_begin(eb_dtxn_mgr *mgr) {
    if (!mgr) return NULL;

    pthread_mutex_lock(&mgr->mutex);

    /* Check capacity */
    if (mgr->txn_count >= mgr->config.max_concurrent_txns) {
        pthread_mutex_unlock(&mgr->mutex);
        return NULL;
    }

    /* Grow array if needed */
    if (mgr->txn_count >= mgr->txn_capacity) {
        int new_cap = mgr->txn_capacity * 2;
        eb_dtxn **new_txns = realloc(mgr->txns, new_cap * sizeof(eb_dtxn *));
        if (!new_txns) {
            pthread_mutex_unlock(&mgr->mutex);
            return NULL;
        }
        mgr->txns = new_txns;
        mgr->txn_capacity = new_cap;
    }

    /* Create transaction */
    eb_dtxn *txn = calloc(1, sizeof(eb_dtxn));
    if (!txn) {
        pthread_mutex_unlock(&mgr->mutex);
        return NULL;
    }

    txn->id = eb_dtxn_generate_id(mgr);
    txn->coordinator_id = mgr->config.node_id;
    txn->state = DTXN_STATE_INIT;
    txn->started_at = dtxn_now_ms();
    txn->timeout_ms = mgr->config.prepare_timeout_ms;

    pthread_mutex_init(&txn->mutex, NULL);
    pthread_cond_init(&txn->cond, NULL);

    mgr->txns[mgr->txn_count++] = txn;
    mgr->txns_started++;

    log_txn(mgr, txn, "BEGIN");

    pthread_mutex_unlock(&mgr->mutex);
    return txn;
}

int eb_dtxn_add_op(eb_dtxn *txn, uint32_t shard_id,
                   const uint8_t *data, size_t len) {
    if (!txn || !data) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    if (txn->state != DTXN_STATE_INIT && txn->state != DTXN_STATE_ACTIVE) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    txn->state = DTXN_STATE_ACTIVE;

    /* Get or create participant for this shard */
    eb_dtxn_participant *part = get_or_add_participant(txn, shard_id, 0);
    if (!part) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_FULL;
    }

    /* Grow ops array if needed */
    if (part->op_count >= part->op_capacity) {
        int new_cap = part->op_capacity * 2;
        eb_dtxn_op *new_ops = realloc(part->ops, new_cap * sizeof(eb_dtxn_op));
        if (!new_ops) {
            pthread_mutex_unlock(&txn->mutex);
            return EB_ERR_NOMEM;
        }
        part->ops = new_ops;
        part->op_capacity = new_cap;
    }

    /* Add operation */
    eb_dtxn_op *op = &part->ops[part->op_count++];
    memset(op, 0, sizeof(eb_dtxn_op));
    op->shard_id = shard_id;
    op->data = malloc(len);
    if (!op->data) {
        part->op_count--;
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_NOMEM;
    }
    memcpy(op->data, data, len);
    op->data_len = len;

    pthread_mutex_unlock(&txn->mutex);
    return EB_OK;
}

/* Send prepare to a participant */
static int send_prepare(eb_dtxn_mgr *mgr, eb_dtxn *txn,
                        eb_dtxn_participant *part) {
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_PREPARE_REQ, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_PREPARE_RESP, false);

    /* Build prepare request */
    eb_rpc_write_uint64(request, txn->id);
    eb_rpc_write_uint64(request, txn->coordinator_id);
    eb_rpc_write_uint32(request, (uint32_t)part->op_count);

    for (int i = 0; i < part->op_count; i++) {
        eb_dtxn_op *op = &part->ops[i];
        eb_rpc_write_uint32(request, (uint32_t)op->data_len);
        eb_rpc_msg_append_body(request, op->data, op->data_len);
    }

    part->prepare_sent = dtxn_now_ms();
    part->state = DTXN_PART_EXECUTING;

    /* Get node address */
    eb_shard_lookup lookup;
    int rc = eb_shard_lookup_int(mgr->config.shard_mgr, "", part->shard_id, &lookup);

    if (rc != EB_OK) {
        eb_rpc_msg_destroy(request);
        eb_rpc_msg_destroy(response);
        part->state = DTXN_PART_FAILED;
        return rc;
    }

    /* Get node info from cluster */
    eb_cluster_node *node = eb_cluster_get_node(mgr->config.cluster, lookup.primary_node);
    if (!node) {
        eb_rpc_msg_destroy(request);
        eb_rpc_msg_destroy(response);
        free(lookup.replica_nodes);
        part->state = DTXN_PART_FAILED;
        return EB_ERR_NOTFOUND;
    }

    part->node_id = node->id;
    snprintf(part->addr, sizeof(part->addr), "%s", node->addr);
    part->port = node->rpc_port;

    /* Send prepare */
    rc = eb_rpc_client_call(mgr->config.rpc_client, part->addr, part->port,
                             request, response);

    if (rc != EB_OK) {
        eb_rpc_msg_destroy(request);
        eb_rpc_msg_destroy(response);
        free(lookup.replica_nodes);
        part->state = DTXN_PART_FAILED;
        return rc;
    }

    /* Parse response */
    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, response->body, response->header.body_len);

    uint64_t resp_txn_id;
    uint8_t prepared;
    eb_rpc_read_uint64(&reader, &resp_txn_id);
    eb_rpc_read_uint8(&reader, &prepared);

    part->prepare_acked = dtxn_now_ms();

    if (prepared) {
        part->state = DTXN_PART_PREPARED;
        rc = EB_OK;
    } else {
        part->state = DTXN_PART_ABORTED;
        rc = EB_ERR_TXN_ABORT;
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);
    free(lookup.replica_nodes);

    return rc;
}

int eb_dtxn_prepare(eb_dtxn_mgr *mgr, eb_dtxn *txn) {
    if (!mgr || !txn) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    if (txn->state != DTXN_STATE_ACTIVE) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    if (txn->participant_count == 0) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    txn->state = DTXN_STATE_PREPARING;

    pthread_mutex_unlock(&txn->mutex);

    /* Send prepare to all participants */
    bool all_prepared = true;

    for (int i = 0; i < txn->participant_count; i++) {
        eb_dtxn_participant *part = &txn->participants[i];
        int rc = send_prepare(mgr, txn, part);
        if (rc != EB_OK) {
            all_prepared = false;
        }
    }

    pthread_mutex_lock(&txn->mutex);

    if (all_prepared) {
        txn->state = DTXN_STATE_PREPARED;
        txn->prepared_at = dtxn_now_ms();
        txn->logged_prepare = true;
        log_txn(mgr, txn, "PREPARED");
    } else {
        txn->state = DTXN_STATE_ABORTING;
    }

    pthread_mutex_unlock(&txn->mutex);

    return all_prepared ? EB_OK : EB_ERR_TXN_ABORT;
}

/* Send commit/abort to a participant */
static int send_decision(eb_dtxn_mgr *mgr, eb_dtxn *txn,
                         eb_dtxn_participant *part, bool commit) {
    eb_rpc_msg *request = eb_rpc_msg_create(
        commit ? RPC_MSG_COMMIT_REQ : RPC_MSG_ABORT_REQ, true);
    eb_rpc_msg *response = eb_rpc_msg_create(
        commit ? RPC_MSG_COMMIT_RESP : RPC_MSG_ABORT_RESP, false);

    eb_rpc_write_uint64(request, txn->id);
    eb_rpc_write_uint64(request, txn->coordinator_id);
    eb_rpc_write_uint8(request, commit ? 1 : 0);

    part->commit_sent = dtxn_now_ms();

    int rc = eb_rpc_client_call(mgr->config.rpc_client, part->addr, part->port,
                                 request, response);

    if (rc == EB_OK) {
        eb_rpc_reader reader;
        eb_rpc_reader_init(&reader, response->body, response->header.body_len);

        uint64_t resp_txn_id;
        uint8_t success;
        eb_rpc_read_uint64(&reader, &resp_txn_id);
        eb_rpc_read_uint8(&reader, &success);

        part->commit_acked = dtxn_now_ms();
        part->state = commit ? DTXN_PART_COMMITTED : DTXN_PART_ABORTED;
    } else {
        part->needs_recovery = true;
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    return rc;
}

int eb_dtxn_commit(eb_dtxn_mgr *mgr, eb_dtxn *txn) {
    if (!mgr || !txn) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    if (txn->state != DTXN_STATE_PREPARED) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    txn->state = DTXN_STATE_COMMITTING;
    txn->timeout_ms = mgr->config.commit_timeout_ms;

    /* Log commit decision before sending (for durability) */
    log_txn(mgr, txn, "COMMITTING");
    txn->logged_commit = true;

    pthread_mutex_unlock(&txn->mutex);

    /* Send commit to all participants */
    bool all_committed = true;

    for (int i = 0; i < txn->participant_count; i++) {
        eb_dtxn_participant *part = &txn->participants[i];
        int rc = send_decision(mgr, txn, part, true);
        if (rc != EB_OK) {
            all_committed = false;
        }
    }

    pthread_mutex_lock(&txn->mutex);

    if (all_committed) {
        txn->state = DTXN_STATE_COMMITTED;
        txn->committed_at = dtxn_now_ms();
        mgr->txns_committed++;
    } else {
        /* Some participants failed, but we're committed */
        /* Recovery thread will retry */
        txn->state = DTXN_STATE_COMMITTING;
    }

    log_txn(mgr, txn, "COMMITTED");

    pthread_cond_broadcast(&txn->cond);

    pthread_mutex_unlock(&txn->mutex);

    /* Invoke callback if set */
    if (txn->callback) {
        txn->callback(txn->callback_ctx, txn, EB_OK);
    }

    return EB_OK;
}

int eb_dtxn_abort(eb_dtxn_mgr *mgr, eb_dtxn *txn) {
    if (!mgr || !txn) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    if (txn->state == DTXN_STATE_COMMITTED ||
        txn->state == DTXN_STATE_ABORTED) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    txn->state = DTXN_STATE_ABORTING;

    pthread_mutex_unlock(&txn->mutex);

    log_txn(mgr, txn, "ABORTING");

    /* Send abort to all participants */
    for (int i = 0; i < txn->participant_count; i++) {
        eb_dtxn_participant *part = &txn->participants[i];
        send_decision(mgr, txn, part, false);
    }

    pthread_mutex_lock(&txn->mutex);

    txn->state = DTXN_STATE_ABORTED;
    mgr->txns_aborted++;

    log_txn(mgr, txn, "ABORTED");

    pthread_cond_broadcast(&txn->cond);

    pthread_mutex_unlock(&txn->mutex);

    /* Invoke callback if set */
    if (txn->callback) {
        txn->callback(txn->callback_ctx, txn, EB_ERR_TXN_ABORT);
    }

    return EB_OK;
}

int eb_dtxn_wait(eb_dtxn *txn, int timeout_ms) {
    if (!txn) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (timeout_ms % 1000) * 1000000;
    if (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }

    while (txn->state != DTXN_STATE_COMMITTED &&
           txn->state != DTXN_STATE_ABORTED &&
           txn->state != DTXN_STATE_FAILED) {
        int rc = pthread_cond_timedwait(&txn->cond, &txn->mutex, &ts);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&txn->mutex);
            return EB_ERR_TIMEOUT;
        }
    }

    eb_dtxn_state state = txn->state;
    pthread_mutex_unlock(&txn->mutex);

    if (state == DTXN_STATE_COMMITTED) {
        return EB_OK;
    } else if (state == DTXN_STATE_ABORTED) {
        return EB_ERR_TXN_ABORT;
    } else {
        return EB_ERR_IO;
    }
}

eb_dtxn_state eb_dtxn_get_state(eb_dtxn *txn) {
    if (!txn) return DTXN_STATE_FAILED;

    pthread_mutex_lock(&txn->mutex);
    eb_dtxn_state state = txn->state;
    pthread_mutex_unlock(&txn->mutex);

    return state;
}

int eb_dtxn_get_result(eb_dtxn *txn, int participant_idx,
                       uint8_t **data, size_t *len) {
    if (!txn || !data || !len) return EB_ERR_INVALID;

    pthread_mutex_lock(&txn->mutex);

    if (participant_idx < 0 || participant_idx >= txn->participant_count) {
        pthread_mutex_unlock(&txn->mutex);
        return EB_ERR_INVALID;
    }

    eb_dtxn_participant *part = &txn->participants[participant_idx];

    /* For now, return first operation's result */
    if (part->op_count > 0 && part->ops[0].result_data) {
        *data = part->ops[0].result_data;
        *len = part->ops[0].result_len;
    } else {
        *data = NULL;
        *len = 0;
    }

    pthread_mutex_unlock(&txn->mutex);
    return EB_OK;
}

/* ============================================================================
 * One-Shot Transaction API
 * ============================================================================ */

int eb_dtxn_execute(eb_dtxn_mgr *mgr, eb_dtxn_op *ops, int op_count,
                    eb_dtxn **txn_out) {
    if (!mgr || !ops || op_count <= 0) return EB_ERR_INVALID;

    eb_dtxn *txn = eb_dtxn_begin(mgr);
    if (!txn) return EB_ERR_NOMEM;

    /* Add all operations */
    for (int i = 0; i < op_count; i++) {
        int rc = eb_dtxn_add_op(txn, ops[i].shard_id, ops[i].data, ops[i].data_len);
        if (rc != EB_OK) {
            eb_dtxn_abort(mgr, txn);
            return rc;
        }
    }

    /* Prepare */
    int rc = eb_dtxn_prepare(mgr, txn);
    if (rc != EB_OK) {
        eb_dtxn_abort(mgr, txn);
        return rc;
    }

    /* Commit */
    rc = eb_dtxn_commit(mgr, txn);
    if (txn_out) *txn_out = txn;

    return rc;
}

int eb_dtxn_execute_async(eb_dtxn_mgr *mgr, eb_dtxn_op *ops, int op_count,
                          void (*callback)(void *ctx, eb_dtxn *txn, int result),
                          void *ctx) {
    if (!mgr || !ops || op_count <= 0 || !callback) return EB_ERR_INVALID;

    eb_dtxn *txn = eb_dtxn_begin(mgr);
    if (!txn) return EB_ERR_NOMEM;

    txn->callback = callback;
    txn->callback_ctx = ctx;

    /* Add all operations */
    for (int i = 0; i < op_count; i++) {
        int rc = eb_dtxn_add_op(txn, ops[i].shard_id, ops[i].data, ops[i].data_len);
        if (rc != EB_OK) {
            eb_dtxn_abort(mgr, txn);
            return rc;
        }
    }

    /* TODO: Execute asynchronously in background thread */
    /* For now, execute synchronously */

    int rc = eb_dtxn_prepare(mgr, txn);
    if (rc != EB_OK) {
        eb_dtxn_abort(mgr, txn);
        return rc;
    }

    return eb_dtxn_commit(mgr, txn);
}

/* ============================================================================
 * Participant API
 * ============================================================================ */

int eb_dtxn_handle_prepare(eb_dtxn_mgr *mgr, eb_dtxn_prepare_req *req,
                           eb_dtxn_prepare_resp *resp) {
    if (!mgr || !req || !resp) return EB_ERR_INVALID;

    resp->txn_id = req->txn_id;
    resp->prepared = true;

    /* TODO: Execute operations and prepare to commit */

    return EB_OK;
}

int eb_dtxn_handle_decision(eb_dtxn_mgr *mgr, eb_dtxn_decision_req *req,
                            eb_dtxn_decision_resp *resp) {
    if (!mgr || !req || !resp) return EB_ERR_INVALID;

    resp->txn_id = req->txn_id;
    resp->success = true;

    /* TODO: Commit or abort based on decision */

    return EB_OK;
}

/* ============================================================================
 * Recovery API
 * ============================================================================ */

int eb_dtxn_recover(eb_dtxn_mgr *mgr) {
    if (!mgr) return EB_ERR_INVALID;

    /* TODO: Read transaction log and recover in-doubt transactions */

    return EB_OK;
}

int eb_dtxn_get_in_doubt(eb_dtxn_mgr *mgr, eb_dtxn ***txns, int *count) {
    if (!mgr || !txns || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    /* Count in-doubt transactions */
    int in_doubt = 0;
    for (int i = 0; i < mgr->txn_count; i++) {
        eb_dtxn *txn = mgr->txns[i];
        if (txn->state == DTXN_STATE_PREPARED ||
            txn->state == DTXN_STATE_COMMITTING) {
            in_doubt++;
        }
    }

    if (in_doubt == 0) {
        *txns = NULL;
        *count = 0;
        pthread_mutex_unlock(&mgr->mutex);
        return EB_OK;
    }

    *txns = malloc(in_doubt * sizeof(eb_dtxn *));
    if (!*txns) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOMEM;
    }

    int idx = 0;
    for (int i = 0; i < mgr->txn_count; i++) {
        eb_dtxn *txn = mgr->txns[i];
        if (txn->state == DTXN_STATE_PREPARED ||
            txn->state == DTXN_STATE_COMMITTING) {
            (*txns)[idx++] = txn;
        }
    }
    *count = in_doubt;

    pthread_mutex_unlock(&mgr->mutex);
    return EB_OK;
}

int eb_dtxn_resolve(eb_dtxn_mgr *mgr, uint64_t txn_id, bool commit) {
    if (!mgr) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    eb_dtxn *txn = find_txn(mgr, txn_id);
    if (!txn) {
        pthread_mutex_unlock(&mgr->mutex);
        return EB_ERR_NOTFOUND;
    }

    pthread_mutex_unlock(&mgr->mutex);

    if (commit) {
        return eb_dtxn_commit(mgr, txn);
    } else {
        return eb_dtxn_abort(mgr, txn);
    }
}

/* ============================================================================
 * Deadlock Detection
 * ============================================================================ */

int eb_dtxn_detect_deadlock(eb_dtxn_mgr *mgr, eb_dtxn_deadlock **deadlock) {
    if (!mgr || !deadlock) return EB_ERR_INVALID;

    *deadlock = NULL;

    /* TODO: Build wait-for graph and detect cycles */
    /* For now, no deadlock detection */

    return EB_OK;
}

void eb_dtxn_deadlock_free(eb_dtxn_deadlock *deadlock) {
    if (!deadlock) return;
    free(deadlock->txn_ids);
    free(deadlock);
}

/* ============================================================================
 * Statistics API
 * ============================================================================ */

int eb_dtxn_get_stats(eb_dtxn_mgr *mgr, eb_dtxn_stats *stats) {
    if (!mgr || !stats) return EB_ERR_INVALID;

    pthread_mutex_lock(&mgr->mutex);

    stats->txns_started = mgr->txns_started;
    stats->txns_committed = mgr->txns_committed;
    stats->txns_aborted = mgr->txns_aborted;
    stats->txns_failed = mgr->txns_failed;
    stats->txns_in_flight = 0;

    /* Count in-flight transactions */
    for (int i = 0; i < mgr->txn_count; i++) {
        eb_dtxn *txn = mgr->txns[i];
        if (txn->state != DTXN_STATE_COMMITTED &&
            txn->state != DTXN_STATE_ABORTED &&
            txn->state != DTXN_STATE_FAILED) {
            stats->txns_in_flight++;
        }
    }

    /* TODO: Calculate timing statistics */
    stats->avg_prepare_time_us = 0;
    stats->avg_commit_time_us = 0;
    stats->avg_total_time_us = 0;
    stats->prepare_timeouts = 0;
    stats->commit_timeouts = 0;
    stats->participant_failures = 0;

    pthread_mutex_unlock(&mgr->mutex);
    return EB_OK;
}
