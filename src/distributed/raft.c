/*
 * EBLite - Raft Consensus Implementation
 */

#include "raft.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>

/* ============================================================================
 * Utilities
 * ============================================================================ */

uint64_t eb_raft_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int eb_raft_random_timeout(int min_ms, int max_ms) {
    return min_ms + (rand() % (max_ms - min_ms + 1));
}

const char *eb_raft_state_name(eb_raft_state state) {
    switch (state) {
        case RAFT_FOLLOWER: return "follower";
        case RAFT_CANDIDATE: return "candidate";
        case RAFT_LEADER: return "leader";
        default: return "unknown";
    }
}

/* ============================================================================
 * Log Operations
 * ============================================================================ */

int eb_raft_log_init(eb_raft_log *log, const char *path) {
    memset(log, 0, sizeof(*log));

    log->capacity = 1024;
    log->entries = calloc(log->capacity, sizeof(eb_raft_entry));
    if (!log->entries) return -1;

    log->first_index = 1;
    log->last_index = 0;

    if (path) {
        log->log_path = strdup(path);
    }

    return 0;
}

void eb_raft_log_destroy(eb_raft_log *log) {
    for (size_t i = 0; i < log->count; i++) {
        free(log->entries[i].data);
    }
    free(log->entries);
    free(log->log_path);

    if (log->log_fd > 0) {
        close(log->log_fd);
    }
}

int eb_raft_log_append(eb_raft_log *log, eb_raft_entry *entry) {
    if (log->count >= log->capacity) {
        size_t new_cap = log->capacity * 2;
        eb_raft_entry *new_entries = realloc(log->entries,
            new_cap * sizeof(eb_raft_entry));
        if (!new_entries) return -1;
        log->entries = new_entries;
        log->capacity = new_cap;
    }

    /* Copy entry */
    eb_raft_entry *dest = &log->entries[log->count];
    *dest = *entry;
    dest->index = log->last_index + 1;

    if (entry->data_len > 0 && entry->data) {
        dest->data = malloc(entry->data_len);
        if (!dest->data) return -1;
        memcpy(dest->data, entry->data, entry->data_len);
    }

    log->count++;
    log->last_index++;

    return 0;
}

int eb_raft_log_truncate(eb_raft_log *log, uint64_t index) {
    if (index < log->first_index) return -1;
    if (index > log->last_index) return 0;

    /* Free entries after index */
    size_t offset = index - log->first_index;
    for (size_t i = offset; i < log->count; i++) {
        free(log->entries[i].data);
    }

    log->count = offset;
    log->last_index = index - 1;

    return 0;
}

eb_raft_entry *eb_raft_log_get(eb_raft_log *log, uint64_t index) {
    if (index < log->first_index || index > log->last_index) {
        return NULL;
    }
    return &log->entries[index - log->first_index];
}

uint64_t eb_raft_log_first_index(eb_raft_log *log) {
    return log->first_index;
}

uint64_t eb_raft_log_last_index(eb_raft_log *log) {
    return log->last_index;
}

uint64_t eb_raft_log_last_term(eb_raft_log *log) {
    if (log->count == 0) return 0;
    return log->entries[log->count - 1].term;
}

/* ============================================================================
 * State Transitions
 * ============================================================================ */

static void become_follower(eb_raft *raft, uint64_t term) {
    raft->state = RAFT_FOLLOWER;
    raft->current_term = term;
    raft->voted_for = 0;
    raft->leader_id = 0;
    raft->election_timeout = eb_raft_random_timeout(
        raft->config.election_timeout_min,
        raft->config.election_timeout_max);
    raft->last_heartbeat = eb_raft_now_ms();
}

static void become_candidate(eb_raft *raft) {
    raft->state = RAFT_CANDIDATE;
    raft->current_term++;
    raft->voted_for = raft->config.node_id;
    raft->leader_id = 0;
    raft->elections_started++;

    /* Reset votes */
    for (int i = 0; i < raft->node_count; i++) {
        raft->nodes[i].voted_for_me = false;
    }

    /* Vote for self */
    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].id == raft->config.node_id) {
            raft->nodes[i].voted_for_me = true;
            break;
        }
    }

    raft->election_timeout = eb_raft_random_timeout(
        raft->config.election_timeout_min,
        raft->config.election_timeout_max);
    raft->last_heartbeat = eb_raft_now_ms();
}

static void become_leader(eb_raft *raft) {
    raft->state = RAFT_LEADER;
    raft->leader_id = raft->config.node_id;
    raft->elections_won++;

    /* Initialize next_index and match_index for all peers */
    uint64_t last_index = eb_raft_log_last_index(&raft->log);
    for (int i = 0; i < raft->node_count; i++) {
        raft->nodes[i].next_index = last_index + 1;
        raft->nodes[i].match_index = 0;
    }

    /* Append no-op entry */
    eb_raft_entry noop = {
        .term = raft->current_term,
        .type = RAFT_ENTRY_NOOP,
    };
    eb_raft_log_append(&raft->log, &noop);
}

/* ============================================================================
 * RPC Handling
 * ============================================================================ */

static int handle_vote_request(eb_raft *raft, eb_raft_vote_request *req,
                               eb_raft_vote_response *resp) {
    resp->term = raft->current_term;
    resp->granted = false;

    /* Reply false if term < currentTerm */
    if (req->term < raft->current_term) {
        return 0;
    }

    /* If term > currentTerm, become follower */
    if (req->term > raft->current_term) {
        become_follower(raft, req->term);
    }

    /* If already voted for someone else, deny */
    if (raft->voted_for != 0 && raft->voted_for != req->candidate_id) {
        return 0;
    }

    /* Check if candidate's log is at least as up-to-date */
    uint64_t last_term = eb_raft_log_last_term(&raft->log);
    uint64_t last_index = eb_raft_log_last_index(&raft->log);

    if (req->last_log_term > last_term ||
        (req->last_log_term == last_term && req->last_log_index >= last_index)) {
        raft->voted_for = req->candidate_id;
        resp->granted = true;
        raft->last_heartbeat = eb_raft_now_ms();
    }

    return 0;
}

static int handle_vote_response(eb_raft *raft, uint64_t from_id,
                                eb_raft_vote_response *resp) {
    if (raft->state != RAFT_CANDIDATE) {
        return 0;
    }

    if (resp->term > raft->current_term) {
        become_follower(raft, resp->term);
        return 0;
    }

    if (!resp->granted) {
        return 0;
    }

    /* Record vote */
    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].id == from_id) {
            raft->nodes[i].voted_for_me = true;
            break;
        }
    }

    /* Check if we have majority */
    int votes = 0;
    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].voted_for_me) votes++;
    }

    if (votes > raft->node_count / 2) {
        become_leader(raft);
    }

    return 0;
}

static int handle_append_request(eb_raft *raft, eb_raft_append_request *req,
                                 eb_raft_append_response *resp) {
    resp->term = raft->current_term;
    resp->success = false;
    resp->match_index = 0;

    /* Reply false if term < currentTerm */
    if (req->term < raft->current_term) {
        return 0;
    }

    /* If term >= currentTerm, recognize leader */
    if (req->term >= raft->current_term) {
        if (raft->state != RAFT_FOLLOWER || req->term > raft->current_term) {
            become_follower(raft, req->term);
        }
        raft->leader_id = req->leader_id;
        raft->last_heartbeat = eb_raft_now_ms();
    }

    /* Check log consistency */
    if (req->prev_log_index > 0) {
        eb_raft_entry *prev = eb_raft_log_get(&raft->log, req->prev_log_index);
        if (!prev || prev->term != req->prev_log_term) {
            resp->match_index = raft->log.last_index;
            return 0;
        }
    }

    /* Append new entries */
    for (int i = 0; i < req->entry_count; i++) {
        uint64_t idx = req->prev_log_index + 1 + i;
        eb_raft_entry *existing = eb_raft_log_get(&raft->log, idx);

        if (existing) {
            if (existing->term != req->entries[i].term) {
                /* Conflict - truncate */
                eb_raft_log_truncate(&raft->log, idx);
                eb_raft_log_append(&raft->log, &req->entries[i]);
            }
        } else {
            eb_raft_log_append(&raft->log, &req->entries[i]);
        }
    }

    /* Update commit index */
    if (req->leader_commit > raft->commit_index) {
        uint64_t last_new = eb_raft_log_last_index(&raft->log);
        raft->commit_index = req->leader_commit < last_new ?
                            req->leader_commit : last_new;
    }

    resp->success = true;
    resp->match_index = eb_raft_log_last_index(&raft->log);

    return 0;
}

static int handle_append_response(eb_raft *raft, uint64_t from_id,
                                  eb_raft_append_response *resp) {
    if (raft->state != RAFT_LEADER) {
        return 0;
    }

    if (resp->term > raft->current_term) {
        become_follower(raft, resp->term);
        return 0;
    }

    /* Find peer */
    eb_raft_node *peer = NULL;
    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].id == from_id) {
            peer = &raft->nodes[i];
            break;
        }
    }
    if (!peer) return -1;

    if (resp->success) {
        peer->match_index = resp->match_index;
        peer->next_index = resp->match_index + 1;

        /* Check if we can advance commit index */
        for (uint64_t n = raft->commit_index + 1;
             n <= eb_raft_log_last_index(&raft->log); n++) {
            eb_raft_entry *entry = eb_raft_log_get(&raft->log, n);
            if (!entry || entry->term != raft->current_term) continue;

            int replicated = 1;  /* Count self */
            for (int i = 0; i < raft->node_count; i++) {
                if (raft->nodes[i].id != raft->config.node_id &&
                    raft->nodes[i].match_index >= n) {
                    replicated++;
                }
            }

            if (replicated > raft->node_count / 2) {
                raft->commit_index = n;
            }
        }
    } else {
        /* Decrement next_index and retry */
        if (peer->next_index > 1) {
            peer->next_index--;
        }
    }

    return 0;
}

/* ============================================================================
 * Ticker (Background Thread)
 * ============================================================================ */

static void apply_committed(eb_raft *raft) {
    while (raft->last_applied < raft->commit_index) {
        raft->last_applied++;
        eb_raft_entry *entry = eb_raft_log_get(&raft->log, raft->last_applied);
        if (entry && raft->callbacks.apply) {
            raft->callbacks.apply(raft->callback_ctx, entry);
        }
        raft->entries_applied++;
    }
}

static void send_heartbeats(eb_raft *raft) {
    if (raft->state != RAFT_LEADER) return;

    for (int i = 0; i < raft->node_count; i++) {
        eb_raft_node *peer = &raft->nodes[i];
        if (peer->id == raft->config.node_id) continue;

        /* Build AppendEntries request */
        eb_raft_append_request req = {
            .term = raft->current_term,
            .leader_id = raft->config.node_id,
            .prev_log_index = peer->next_index - 1,
            .leader_commit = raft->commit_index,
        };

        if (req.prev_log_index > 0) {
            eb_raft_entry *prev = eb_raft_log_get(&raft->log, req.prev_log_index);
            req.prev_log_term = prev ? prev->term : 0;
        }

        /* Collect entries to send */
        int max_entries = raft->config.max_entries_per_rpc;
        eb_raft_entry entries[16];
        int entry_count = 0;

        for (uint64_t idx = peer->next_index;
             idx <= eb_raft_log_last_index(&raft->log) && entry_count < max_entries;
             idx++) {
            eb_raft_entry *e = eb_raft_log_get(&raft->log, idx);
            if (e) {
                entries[entry_count++] = *e;
            }
        }

        req.entries = entries;
        req.entry_count = entry_count;

        /* Send via callback */
        if (raft->callbacks.send) {
            /* Serialize and send (simplified) */
            uint8_t buf[4096];
            buf[0] = RAFT_MSG_APPEND_REQUEST;
            memcpy(buf + 1, &req, sizeof(req) - sizeof(req.entries));
            raft->callbacks.send(raft->callback_ctx, peer->id, buf, 256);
        }
    }
}

static void start_election(eb_raft *raft) {
    become_candidate(raft);

    /* Send RequestVote to all peers */
    for (int i = 0; i < raft->node_count; i++) {
        eb_raft_node *peer = &raft->nodes[i];
        if (peer->id == raft->config.node_id) continue;

        eb_raft_vote_request req = {
            .term = raft->current_term,
            .candidate_id = raft->config.node_id,
            .last_log_index = eb_raft_log_last_index(&raft->log),
            .last_log_term = eb_raft_log_last_term(&raft->log),
        };

        if (raft->callbacks.send) {
            uint8_t buf[256];
            buf[0] = RAFT_MSG_VOTE_REQUEST;
            memcpy(buf + 1, &req, sizeof(req));
            raft->callbacks.send(raft->callback_ctx, peer->id, buf, sizeof(req) + 1);
        }
    }
}

static void *ticker_thread(void *arg) {
    eb_raft *raft = arg;

    while (raft->running) {
        pthread_mutex_lock(&raft->mutex);

        uint64_t now = eb_raft_now_ms();
        uint64_t elapsed = now - raft->last_heartbeat;

        /* Apply committed entries */
        apply_committed(raft);

        if (raft->state == RAFT_LEADER) {
            /* Send heartbeats periodically */
            if (elapsed >= (uint64_t)raft->config.heartbeat_interval) {
                send_heartbeats(raft);
                raft->last_heartbeat = now;
            }
        } else {
            /* Check election timeout */
            if (elapsed >= raft->election_timeout) {
                start_election(raft);
            }
        }

        pthread_mutex_unlock(&raft->mutex);

        /* Sleep for a tick */
        usleep(10000);  /* 10ms */
    }

    return NULL;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

eb_raft *eb_raft_create(eb_raft_config *config, eb_raft_callbacks *callbacks,
                         void *ctx) {
    eb_raft *raft = calloc(1, sizeof(eb_raft));
    if (!raft) return NULL;

    raft->config = *config;
    raft->callbacks = *callbacks;
    raft->callback_ctx = ctx;

    /* Default timeouts */
    if (raft->config.election_timeout_min == 0) {
        raft->config.election_timeout_min = 150;
    }
    if (raft->config.election_timeout_max == 0) {
        raft->config.election_timeout_max = 300;
    }
    if (raft->config.heartbeat_interval == 0) {
        raft->config.heartbeat_interval = 50;
    }
    if (raft->config.max_entries_per_rpc == 0) {
        raft->config.max_entries_per_rpc = 16;
    }

    /* Initialize log */
    char log_path[512] = {0};
    if (config->data_dir) {
        snprintf(log_path, sizeof(log_path), "%s/raft.log", config->data_dir);
    }
    if (eb_raft_log_init(&raft->log, log_path[0] ? log_path : NULL) != 0) {
        free(raft);
        return NULL;
    }

    /* Initialize state */
    raft->state = RAFT_FOLLOWER;
    raft->current_term = 0;
    raft->voted_for = 0;
    raft->commit_index = 0;
    raft->last_applied = 0;
    raft->election_timeout = eb_raft_random_timeout(
        raft->config.election_timeout_min,
        raft->config.election_timeout_max);
    raft->last_heartbeat = eb_raft_now_ms();

    pthread_mutex_init(&raft->mutex, NULL);
    pthread_cond_init(&raft->cond, NULL);

    return raft;
}

void eb_raft_destroy(eb_raft *raft) {
    if (!raft) return;

    eb_raft_stop(raft);

    eb_raft_log_destroy(&raft->log);
    if (raft->snapshot) {
        free(raft->snapshot->data);
        free(raft->snapshot);
    }

    pthread_mutex_destroy(&raft->mutex);
    pthread_cond_destroy(&raft->cond);

    free(raft);
}

int eb_raft_start(eb_raft *raft) {
    pthread_mutex_lock(&raft->mutex);

    if (raft->running) {
        pthread_mutex_unlock(&raft->mutex);
        return 0;
    }

    raft->running = true;
    raft->last_heartbeat = eb_raft_now_ms();

    pthread_create(&raft->ticker_thread, NULL, ticker_thread, raft);

    pthread_mutex_unlock(&raft->mutex);
    return 0;
}

int eb_raft_stop(eb_raft *raft) {
    pthread_mutex_lock(&raft->mutex);

    if (!raft->running) {
        pthread_mutex_unlock(&raft->mutex);
        return 0;
    }

    raft->running = false;

    pthread_mutex_unlock(&raft->mutex);

    pthread_join(raft->ticker_thread, NULL);

    return 0;
}

int eb_raft_submit(eb_raft *raft, uint8_t *data, size_t len, uint64_t *index) {
    pthread_mutex_lock(&raft->mutex);

    if (raft->state != RAFT_LEADER) {
        pthread_mutex_unlock(&raft->mutex);
        return -1;  /* Not leader */
    }

    eb_raft_entry entry = {
        .term = raft->current_term,
        .type = RAFT_ENTRY_COMMAND,
        .data = data,
        .data_len = len,
    };

    if (eb_raft_log_append(&raft->log, &entry) != 0) {
        pthread_mutex_unlock(&raft->mutex);
        return -1;
    }

    if (index) {
        *index = eb_raft_log_last_index(&raft->log);
    }

    pthread_mutex_unlock(&raft->mutex);
    return 0;
}

int eb_raft_add_node(eb_raft *raft, uint64_t node_id, const char *addr) {
    pthread_mutex_lock(&raft->mutex);

    if (raft->node_count >= EB_RAFT_MAX_NODES) {
        pthread_mutex_unlock(&raft->mutex);
        return -1;
    }

    /* Check if already exists */
    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].id == node_id) {
            pthread_mutex_unlock(&raft->mutex);
            return 0;
        }
    }

    eb_raft_node *node = &raft->nodes[raft->node_count++];
    node->id = node_id;
    strncpy(node->addr, addr, sizeof(node->addr) - 1);
    node->next_index = eb_raft_log_last_index(&raft->log) + 1;
    node->match_index = 0;

    pthread_mutex_unlock(&raft->mutex);
    return 0;
}

int eb_raft_remove_node(eb_raft *raft, uint64_t node_id) {
    pthread_mutex_lock(&raft->mutex);

    for (int i = 0; i < raft->node_count; i++) {
        if (raft->nodes[i].id == node_id) {
            /* Shift remaining nodes */
            for (int j = i; j < raft->node_count - 1; j++) {
                raft->nodes[j] = raft->nodes[j + 1];
            }
            raft->node_count--;
            pthread_mutex_unlock(&raft->mutex);
            return 0;
        }
    }

    pthread_mutex_unlock(&raft->mutex);
    return -1;
}

int eb_raft_bootstrap(eb_raft *raft) {
    pthread_mutex_lock(&raft->mutex);

    /* Add self as only node */
    eb_raft_add_node(raft, raft->config.node_id, raft->config.node_addr);

    /* Become leader immediately */
    raft->current_term = 1;
    raft->voted_for = raft->config.node_id;
    become_leader(raft);

    pthread_mutex_unlock(&raft->mutex);
    return 0;
}

eb_raft_state eb_raft_get_state(eb_raft *raft) {
    return raft->state;
}

uint64_t eb_raft_get_leader(eb_raft *raft) {
    return raft->leader_id;
}

uint64_t eb_raft_get_term(eb_raft *raft) {
    return raft->current_term;
}

uint64_t eb_raft_get_commit_index(eb_raft *raft) {
    return raft->commit_index;
}

bool eb_raft_is_leader(eb_raft *raft) {
    return raft->state == RAFT_LEADER;
}

int eb_raft_wait_leader(eb_raft *raft, int timeout_ms) {
    uint64_t deadline = eb_raft_now_ms() + timeout_ms;

    pthread_mutex_lock(&raft->mutex);

    while (raft->leader_id == 0 && eb_raft_now_ms() < deadline) {
        struct timespec ts;
        ts.tv_sec = timeout_ms / 1000;
        ts.tv_nsec = (timeout_ms % 1000) * 1000000;
        pthread_cond_timedwait(&raft->cond, &raft->mutex, &ts);
    }

    bool have_leader = raft->leader_id != 0;
    pthread_mutex_unlock(&raft->mutex);

    return have_leader ? 0 : -1;
}

int eb_raft_receive(eb_raft *raft, uint64_t from_id, uint8_t *data, size_t len) {
    if (len < 1) return -1;

    pthread_mutex_lock(&raft->mutex);

    eb_raft_msg_type msg_type = data[0];
    uint8_t *payload = data + 1;

    switch (msg_type) {
        case RAFT_MSG_VOTE_REQUEST: {
            eb_raft_vote_request *req = (eb_raft_vote_request *)payload;
            eb_raft_vote_response resp;
            handle_vote_request(raft, req, &resp);
            /* Send response */
            if (raft->callbacks.send) {
                uint8_t buf[64];
                buf[0] = RAFT_MSG_VOTE_RESPONSE;
                memcpy(buf + 1, &resp, sizeof(resp));
                raft->callbacks.send(raft->callback_ctx, from_id, buf,
                                    sizeof(resp) + 1);
            }
            break;
        }
        case RAFT_MSG_VOTE_RESPONSE: {
            eb_raft_vote_response *resp = (eb_raft_vote_response *)payload;
            handle_vote_response(raft, from_id, resp);
            break;
        }
        case RAFT_MSG_APPEND_REQUEST: {
            eb_raft_append_request *req = (eb_raft_append_request *)payload;
            eb_raft_append_response resp;
            handle_append_request(raft, req, &resp);
            /* Send response */
            if (raft->callbacks.send) {
                uint8_t buf[64];
                buf[0] = RAFT_MSG_APPEND_RESPONSE;
                memcpy(buf + 1, &resp, sizeof(resp));
                raft->callbacks.send(raft->callback_ctx, from_id, buf,
                                    sizeof(resp) + 1);
            }
            break;
        }
        case RAFT_MSG_APPEND_RESPONSE: {
            eb_raft_append_response *resp = (eb_raft_append_response *)payload;
            handle_append_response(raft, from_id, resp);
            break;
        }
        default:
            pthread_mutex_unlock(&raft->mutex);
            return -1;
    }

    pthread_mutex_unlock(&raft->mutex);
    return 0;
}
