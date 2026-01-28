/*
 * EBLite - Cluster Management Implementation
 */

#include "cluster.h"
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

static uint64_t cluster_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

const char *eb_cluster_node_state_name(eb_cluster_node_state state) {
    switch (state) {
        case CLUSTER_NODE_UNKNOWN:  return "UNKNOWN";
        case CLUSTER_NODE_JOINING:  return "JOINING";
        case CLUSTER_NODE_ACTIVE:   return "ACTIVE";
        case CLUSTER_NODE_SUSPECT:  return "SUSPECT";
        case CLUSTER_NODE_DEAD:     return "DEAD";
        case CLUSTER_NODE_LEAVING:  return "LEAVING";
        case CLUSTER_NODE_LEFT:     return "LEFT";
        default:                    return "UNKNOWN";
    }
}

const char *eb_cluster_event_type_name(eb_cluster_event_type type) {
    switch (type) {
        case CLUSTER_EVENT_NODE_JOINED:     return "NODE_JOINED";
        case CLUSTER_EVENT_NODE_LEFT:       return "NODE_LEFT";
        case CLUSTER_EVENT_NODE_SUSPECT:    return "NODE_SUSPECT";
        case CLUSTER_EVENT_NODE_DEAD:       return "NODE_DEAD";
        case CLUSTER_EVENT_LEADER_CHANGED:  return "LEADER_CHANGED";
        case CLUSTER_EVENT_TOPOLOGY_CHANGED: return "TOPOLOGY_CHANGED";
        default:                            return "UNKNOWN";
    }
}

uint64_t eb_cluster_generate_node_id(const char *addr) {
    if (!addr) return 0;
    return eb_hash_fnv1a(addr, strlen(addr));
}

/* Fire cluster event */
static void fire_event(eb_cluster *cluster, eb_cluster_event_type type,
                       uint64_t node_id, uint64_t new_leader_id) {
    if (!cluster->config.event_cb) return;

    eb_cluster_event event = {
        .type = type,
        .node_id = node_id,
        .new_leader_id = new_leader_id,
        .timestamp = cluster_now_ms()
    };

    cluster->config.event_cb(cluster->config.event_ctx, &event);
}

/* Find node by ID */
static eb_cluster_node *find_node(eb_cluster *cluster, uint64_t node_id) {
    for (int i = 0; i < cluster->node_count; i++) {
        if (cluster->nodes[i].id == node_id) {
            return &cluster->nodes[i];
        }
    }
    return NULL;
}

/* Add node to cluster */
static int add_node(eb_cluster *cluster, eb_cluster_node *node) {
    if (cluster->node_count >= EB_CLUSTER_MAX_NODES) {
        return EB_ERR_FULL;
    }

    /* Check if already exists */
    if (find_node(cluster, node->id)) {
        return EB_ERR_EXISTS;
    }

    cluster->nodes[cluster->node_count++] = *node;
    cluster->topology_version++;

    fire_event(cluster, CLUSTER_EVENT_NODE_JOINED, node->id, 0);
    fire_event(cluster, CLUSTER_EVENT_TOPOLOGY_CHANGED, 0, 0);

    return EB_OK;
}

/* Remove node from cluster */
static int remove_node(eb_cluster *cluster, uint64_t node_id) {
    for (int i = 0; i < cluster->node_count; i++) {
        if (cluster->nodes[i].id == node_id) {
            /* Free shard list */
            free(cluster->nodes[i].shard_ids);

            /* Move last node to this slot */
            if (i < cluster->node_count - 1) {
                cluster->nodes[i] = cluster->nodes[cluster->node_count - 1];
            }
            cluster->node_count--;
            cluster->topology_version++;

            fire_event(cluster, CLUSTER_EVENT_NODE_LEFT, node_id, 0);
            fire_event(cluster, CLUSTER_EVENT_TOPOLOGY_CHANGED, 0, 0);

            return EB_OK;
        }
    }
    return EB_ERR_NOTFOUND;
}

/* ============================================================================
 * Gossip Protocol
 * ============================================================================ */

/* Serialize gossip message */
static int serialize_gossip(eb_gossip_msg *msg, eb_rpc_msg *rpc_msg) {
    eb_rpc_write_uint64(rpc_msg, msg->from_id);
    eb_rpc_write_uint64(rpc_msg, msg->generation);
    eb_rpc_write_uint8(rpc_msg, (uint8_t)msg->update_count);

    for (int i = 0; i < msg->update_count; i++) {
        eb_rpc_write_uint64(rpc_msg, msg->updates[i].node_id);
        eb_rpc_write_uint8(rpc_msg, (uint8_t)msg->updates[i].state);
        eb_rpc_write_uint64(rpc_msg, msg->updates[i].generation);
        eb_rpc_write_uint32(rpc_msg, msg->updates[i].load);
    }

    return EB_OK;
}

/* Deserialize gossip message */
static int deserialize_gossip(eb_rpc_reader *reader, eb_gossip_msg *msg) {
    int rc;

    rc = eb_rpc_read_uint64(reader, &msg->from_id);
    if (rc != EB_OK) return rc;

    rc = eb_rpc_read_uint64(reader, &msg->generation);
    if (rc != EB_OK) return rc;

    uint8_t count;
    rc = eb_rpc_read_uint8(reader, &count);
    if (rc != EB_OK) return rc;
    msg->update_count = count;

    for (int i = 0; i < msg->update_count && i < 16; i++) {
        rc = eb_rpc_read_uint64(reader, &msg->updates[i].node_id);
        if (rc != EB_OK) return rc;

        uint8_t state;
        rc = eb_rpc_read_uint8(reader, &state);
        if (rc != EB_OK) return rc;
        msg->updates[i].state = (eb_cluster_node_state)state;

        rc = eb_rpc_read_uint64(reader, &msg->updates[i].generation);
        if (rc != EB_OK) return rc;

        rc = eb_rpc_read_uint32(reader, &msg->updates[i].load);
        if (rc != EB_OK) return rc;
    }

    return EB_OK;
}

/* Build gossip message with node updates */
static void build_gossip(eb_cluster *cluster, eb_gossip_msg *msg) {
    msg->from_id = cluster->self.id;
    msg->generation = cluster->self.generation;
    msg->update_count = 0;

    /* Include self */
    if (msg->update_count < 16) {
        msg->updates[msg->update_count].node_id = cluster->self.id;
        msg->updates[msg->update_count].state = cluster->self.state;
        msg->updates[msg->update_count].generation = cluster->self.generation;
        msg->updates[msg->update_count].load = cluster->self.load;
        msg->update_count++;
    }

    /* Include some other nodes */
    for (int i = 0; i < cluster->node_count && msg->update_count < 16; i++) {
        eb_cluster_node *node = &cluster->nodes[i];
        if (node->id == cluster->self.id) continue;

        msg->updates[msg->update_count].node_id = node->id;
        msg->updates[msg->update_count].state = node->state;
        msg->updates[msg->update_count].generation = node->generation;
        msg->updates[msg->update_count].load = node->load;
        msg->update_count++;
    }
}

/* Process received gossip */
static void process_gossip(eb_cluster *cluster, eb_gossip_msg *msg) {
    pthread_mutex_lock(&cluster->mutex);

    uint64_t now = cluster_now_ms();

    for (int i = 0; i < msg->update_count; i++) {
        uint64_t node_id = msg->updates[i].node_id;
        if (node_id == cluster->self.id) continue;

        eb_cluster_node *node = find_node(cluster, node_id);
        if (!node) {
            /* New node discovered */
            if (cluster->node_count < EB_CLUSTER_MAX_NODES) {
                eb_cluster_node new_node = {0};
                new_node.id = node_id;
                new_node.state = msg->updates[i].state;
                new_node.generation = msg->updates[i].generation;
                new_node.load = msg->updates[i].load;
                new_node.last_gossip = now;

                add_node(cluster, &new_node);
            }
        } else {
            /* Update existing node */
            if (msg->updates[i].generation > node->generation) {
                /* Newer generation wins */
                node->state = msg->updates[i].state;
                node->generation = msg->updates[i].generation;
                node->load = msg->updates[i].load;
                node->suspicion_count = 0;
            } else if (msg->updates[i].generation == node->generation) {
                /* Same generation, update state if more severe */
                if (msg->updates[i].state > node->state) {
                    eb_cluster_node_state old_state = node->state;
                    node->state = msg->updates[i].state;

                    if (old_state < CLUSTER_NODE_SUSPECT &&
                        node->state >= CLUSTER_NODE_SUSPECT) {
                        fire_event(cluster, CLUSTER_EVENT_NODE_SUSPECT,
                                   node_id, 0);
                    }
                    if (old_state < CLUSTER_NODE_DEAD &&
                        node->state >= CLUSTER_NODE_DEAD) {
                        fire_event(cluster, CLUSTER_EVENT_NODE_DEAD,
                                   node_id, 0);
                    }
                }
                node->load = msg->updates[i].load;
            }
            node->last_gossip = now;
        }
    }

    cluster->gossip_recv++;
    pthread_mutex_unlock(&cluster->mutex);
}

/* Send gossip to random node */
static void send_gossip(eb_cluster *cluster) {
    pthread_mutex_lock(&cluster->mutex);

    if (cluster->node_count == 0) {
        pthread_mutex_unlock(&cluster->mutex);
        return;
    }

    /* Pick random node */
    int idx = rand() % cluster->node_count;
    eb_cluster_node *target = &cluster->nodes[idx];

    /* Skip self and dead nodes */
    if (target->id == cluster->self.id ||
        target->state >= CLUSTER_NODE_DEAD) {
        pthread_mutex_unlock(&cluster->mutex);
        return;
    }

    /* Build gossip message */
    eb_gossip_msg gossip;
    build_gossip(cluster, &gossip);

    char addr[64];
    snprintf(addr, sizeof(addr), "%s", target->addr);
    uint16_t port = target->rpc_port;

    pthread_mutex_unlock(&cluster->mutex);

    /* Send via RPC */
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_GOSSIP, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_GOSSIP, false);

    serialize_gossip(&gossip, request);

    int rc = eb_rpc_client_call(cluster->rpc_client, addr, port,
                                 request, response);

    if (rc == EB_OK && response->header.body_len > 0) {
        /* Process response gossip */
        eb_rpc_reader reader;
        eb_rpc_reader_init(&reader, response->body, response->header.body_len);

        eb_gossip_msg resp_gossip;
        if (deserialize_gossip(&reader, &resp_gossip) == EB_OK) {
            process_gossip(cluster, &resp_gossip);
        }
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    pthread_mutex_lock(&cluster->mutex);
    cluster->gossip_sent++;
    cluster->gossip_round++;
    pthread_mutex_unlock(&cluster->mutex);
}

/* Gossip thread */
static void *gossip_thread_func(void *arg) {
    eb_cluster *cluster = (eb_cluster *)arg;
    int interval = cluster->config.gossip_interval_ms;
    if (interval <= 0) interval = 1000;

    while (cluster->running) {
        send_gossip(cluster);
        usleep(interval * 1000);
    }

    return NULL;
}

/* ============================================================================
 * Health Monitoring
 * ============================================================================ */

/* Check node health */
static void check_node_health(eb_cluster *cluster) {
    uint64_t now = cluster_now_ms();
    int suspect_timeout = cluster->config.suspect_timeout_ms;
    int dead_timeout = cluster->config.dead_timeout_ms;

    if (suspect_timeout <= 0) suspect_timeout = 5000;
    if (dead_timeout <= 0) dead_timeout = 30000;

    pthread_mutex_lock(&cluster->mutex);

    for (int i = 0; i < cluster->node_count; i++) {
        eb_cluster_node *node = &cluster->nodes[i];
        if (node->id == cluster->self.id) continue;
        if (node->state >= CLUSTER_NODE_DEAD) continue;

        uint64_t silence = now - node->last_heartbeat;

        if (node->state == CLUSTER_NODE_ACTIVE) {
            if (silence > (uint64_t)suspect_timeout) {
                node->state = CLUSTER_NODE_SUSPECT;
                node->suspicion_count = 1;
                fire_event(cluster, CLUSTER_EVENT_NODE_SUSPECT, node->id, 0);
            }
        } else if (node->state == CLUSTER_NODE_SUSPECT) {
            if (silence > (uint64_t)dead_timeout) {
                node->state = CLUSTER_NODE_DEAD;
                fire_event(cluster, CLUSTER_EVENT_NODE_DEAD, node->id, 0);
                cluster->topology_version++;
            }
        }
    }

    pthread_mutex_unlock(&cluster->mutex);
}

/* Send heartbeat to a node */
static void send_heartbeat(eb_cluster *cluster, eb_cluster_node *target) {
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_HEARTBEAT, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_HEARTBEAT, false);

    eb_rpc_write_uint64(request, cluster->self.id);
    eb_rpc_write_uint64(request, cluster->self.generation);

    int rc = eb_rpc_client_call(cluster->rpc_client, target->addr,
                                 target->rpc_port, request, response);

    if (rc == EB_OK) {
        pthread_mutex_lock(&cluster->mutex);
        target->last_heartbeat = cluster_now_ms();
        if (target->state == CLUSTER_NODE_SUSPECT) {
            target->state = CLUSTER_NODE_ACTIVE;
            target->suspicion_count = 0;
        }
        cluster->heartbeats_recv++;
        pthread_mutex_unlock(&cluster->mutex);
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    pthread_mutex_lock(&cluster->mutex);
    cluster->heartbeats_sent++;
    pthread_mutex_unlock(&cluster->mutex);
}

/* Health check thread */
static void *health_thread_func(void *arg) {
    eb_cluster *cluster = (eb_cluster *)arg;
    int interval = cluster->config.heartbeat_interval_ms;
    if (interval <= 0) interval = 1000;

    while (cluster->running) {
        check_node_health(cluster);

        /* Send heartbeats to suspect nodes */
        pthread_mutex_lock(&cluster->mutex);
        for (int i = 0; i < cluster->node_count; i++) {
            eb_cluster_node *node = &cluster->nodes[i];
            if (node->id == cluster->self.id) continue;
            if (node->state == CLUSTER_NODE_SUSPECT) {
                pthread_mutex_unlock(&cluster->mutex);
                send_heartbeat(cluster, node);
                pthread_mutex_lock(&cluster->mutex);
            }
        }
        pthread_mutex_unlock(&cluster->mutex);

        usleep(interval * 1000);
    }

    return NULL;
}

/* ============================================================================
 * RPC Handlers
 * ============================================================================ */

/* Handle gossip request */
static int handle_gossip(void *ctx, eb_rpc_conn *conn,
                         eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_cluster *cluster = (eb_cluster *)ctx;
    (void)conn;

    /* Deserialize incoming gossip */
    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    eb_gossip_msg gossip;
    int rc = deserialize_gossip(&reader, &gossip);
    if (rc != EB_OK) return rc;

    /* Process it */
    process_gossip(cluster, &gossip);

    /* Build response with our gossip */
    eb_gossip_msg resp_gossip;
    pthread_mutex_lock(&cluster->mutex);
    build_gossip(cluster, &resp_gossip);
    pthread_mutex_unlock(&cluster->mutex);

    serialize_gossip(&resp_gossip, response);

    return EB_OK;
}

/* Handle heartbeat request */
static int handle_heartbeat(void *ctx, eb_rpc_conn *conn,
                           eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_cluster *cluster = (eb_cluster *)ctx;
    (void)conn;

    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    uint64_t from_id, generation;
    eb_rpc_read_uint64(&reader, &from_id);
    eb_rpc_read_uint64(&reader, &generation);

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, from_id);
    if (node) {
        node->last_heartbeat = cluster_now_ms();
        if (node->state == CLUSTER_NODE_SUSPECT) {
            node->state = CLUSTER_NODE_ACTIVE;
        }
    }

    /* Send our ID back */
    eb_rpc_write_uint64(response, cluster->self.id);
    eb_rpc_write_uint64(response, cluster->self.generation);

    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* Handle join request */
static int handle_join(void *ctx, eb_rpc_conn *conn,
                       eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_cluster *cluster = (eb_cluster *)ctx;
    (void)conn;

    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    /* Read joining node info */
    eb_cluster_node new_node = {0};
    eb_rpc_read_uint64(&reader, &new_node.id);
    eb_rpc_read_string(&reader, new_node.name, sizeof(new_node.name));
    eb_rpc_read_string(&reader, new_node.addr, sizeof(new_node.addr));

    uint16_t port;
    eb_rpc_read_uint16(&reader, &port);
    new_node.rpc_port = port;
    eb_rpc_read_uint16(&reader, &port);
    new_node.raft_port = port;

    uint32_t roles;
    eb_rpc_read_uint32(&reader, &roles);
    new_node.roles = roles;

    new_node.state = CLUSTER_NODE_ACTIVE;
    new_node.generation = 1;
    new_node.last_heartbeat = cluster_now_ms();

    /* Add to cluster */
    pthread_mutex_lock(&cluster->mutex);

    int rc = EB_OK;
    if (!find_node(cluster, new_node.id)) {
        rc = add_node(cluster, &new_node);
    }

    /* Send current topology */
    eb_rpc_write_uint8(response, rc == EB_OK ? RPC_STATUS_OK : RPC_STATUS_ERROR);
    eb_rpc_write_uint64(response, cluster->leader_id);
    eb_rpc_write_uint32(response, (uint32_t)cluster->node_count);

    for (int i = 0; i < cluster->node_count; i++) {
        eb_cluster_node *node = &cluster->nodes[i];
        eb_rpc_write_uint64(response, node->id);
        eb_rpc_write_string(response, node->name);
        eb_rpc_write_string(response, node->addr);
        eb_rpc_write_uint16(response, node->rpc_port);
        eb_rpc_write_uint16(response, node->raft_port);
        eb_rpc_write_uint32(response, node->roles);
        eb_rpc_write_uint8(response, (uint8_t)node->state);
    }

    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* Handle leave request */
static int handle_leave(void *ctx, eb_rpc_conn *conn,
                        eb_rpc_msg *request, eb_rpc_msg *response) {
    eb_cluster *cluster = (eb_cluster *)ctx;
    (void)conn;

    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, request->body, request->header.body_len);

    uint64_t leaving_id;
    eb_rpc_read_uint64(&reader, &leaving_id);

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, leaving_id);
    if (node) {
        node->state = CLUSTER_NODE_LEFT;
        fire_event(cluster, CLUSTER_EVENT_NODE_LEFT, leaving_id, 0);
    }

    eb_rpc_write_uint8(response, RPC_STATUS_OK);

    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* ============================================================================
 * Cluster API
 * ============================================================================ */

eb_cluster *eb_cluster_create(eb_cluster_config *config) {
    if (!config) return NULL;

    eb_cluster *cluster = calloc(1, sizeof(eb_cluster));
    if (!cluster) return NULL;

    cluster->config = *config;

    /* Initialize self */
    cluster->self.id = config->node_id;
    snprintf(cluster->self.name, sizeof(cluster->self.name), "%s",
             config->node_name);
    snprintf(cluster->self.addr, sizeof(cluster->self.addr), "%s",
             config->node_addr);
    cluster->self.rpc_port = config->rpc_port;
    cluster->self.raft_port = config->raft_port;
    cluster->self.roles = config->roles;
    cluster->self.state = CLUSTER_NODE_JOINING;
    cluster->self.generation = 1;

    pthread_mutex_init(&cluster->mutex, NULL);

    /* Create RPC client */
    eb_rpc_client_config client_config = {
        .connect_timeout_ms = 5000,
        .request_timeout_ms = 5000,
        .pool_size = 5,
        .max_retries = 3,
        .retry_base_ms = 100
    };
    cluster->rpc_client = eb_rpc_client_create(&client_config);
    if (!cluster->rpc_client) {
        pthread_mutex_destroy(&cluster->mutex);
        free(cluster);
        return NULL;
    }

    /* Create RPC server */
    eb_rpc_server_config server_config = {0};
    snprintf(server_config.bind_addr, sizeof(server_config.bind_addr), "%s",
             config->node_addr);
    server_config.port = config->rpc_port;

    cluster->rpc_server = eb_rpc_server_create(&server_config);
    if (!cluster->rpc_server) {
        eb_rpc_client_destroy(cluster->rpc_client);
        pthread_mutex_destroy(&cluster->mutex);
        free(cluster);
        return NULL;
    }

    /* Register RPC handlers */
    eb_rpc_server_register(cluster->rpc_server, RPC_MSG_GOSSIP, handle_gossip);
    eb_rpc_server_register(cluster->rpc_server, RPC_MSG_HEARTBEAT, handle_heartbeat);
    eb_rpc_server_register(cluster->rpc_server, RPC_MSG_JOIN_REQ, handle_join);
    eb_rpc_server_register(cluster->rpc_server, RPC_MSG_LEAVE_REQ, handle_leave);
    eb_rpc_server_set_context(cluster->rpc_server, cluster);

    return cluster;
}

void eb_cluster_destroy(eb_cluster *cluster) {
    if (!cluster) return;

    eb_cluster_stop(cluster);

    eb_rpc_server_destroy(cluster->rpc_server);
    eb_rpc_client_destroy(cluster->rpc_client);

    /* Free shard lists */
    for (int i = 0; i < cluster->node_count; i++) {
        free(cluster->nodes[i].shard_ids);
    }
    free(cluster->self.shard_ids);

    if (cluster->raft) {
        eb_raft_destroy(cluster->raft);
    }

    pthread_mutex_destroy(&cluster->mutex);
    free(cluster);
}

int eb_cluster_start(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;

    cluster->running = true;

    /* Start RPC server */
    int rc = eb_rpc_server_start(cluster->rpc_server);
    if (rc != EB_OK) {
        cluster->running = false;
        return rc;
    }

    /* Start gossip thread */
    pthread_create(&cluster->gossip_thread, NULL, gossip_thread_func, cluster);

    /* Start health thread */
    pthread_create(&cluster->health_thread, NULL, health_thread_func, cluster);

    return EB_OK;
}

int eb_cluster_stop(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;
    if (!cluster->running) return EB_OK;

    cluster->running = false;

    pthread_join(cluster->gossip_thread, NULL);
    pthread_join(cluster->health_thread, NULL);

    eb_rpc_server_stop(cluster->rpc_server);

    return EB_OK;
}

int eb_cluster_join(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;
    if (cluster->config.seed_count == 0) return EB_ERR_INVALID;

    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_JOIN_REQ, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_JOIN_RESP, false);

    /* Build join request */
    eb_rpc_write_uint64(request, cluster->self.id);
    eb_rpc_write_string(request, cluster->self.name);
    eb_rpc_write_string(request, cluster->self.addr);
    eb_rpc_write_uint16(request, cluster->self.rpc_port);
    eb_rpc_write_uint16(request, cluster->self.raft_port);
    eb_rpc_write_uint32(request, cluster->self.roles);

    int rc = EB_ERR_IO;

    /* Try each seed */
    for (int i = 0; i < cluster->config.seed_count; i++) {
        /* Parse seed address */
        char host[64];
        uint16_t port = EB_RPC_DEFAULT_PORT;
        char *addr = cluster->config.seed_addrs[i];

        char *colon = strchr(addr, ':');
        if (colon) {
            size_t len = colon - addr;
            if (len >= sizeof(host)) len = sizeof(host) - 1;
            memcpy(host, addr, len);
            host[len] = '\0';
            port = (uint16_t)atoi(colon + 1);
        } else {
            snprintf(host, sizeof(host), "%s", addr);
        }

        rc = eb_rpc_client_call(cluster->rpc_client, host, port,
                                 request, response);
        if (rc == EB_OK) break;
    }

    if (rc != EB_OK) {
        eb_rpc_msg_destroy(request);
        eb_rpc_msg_destroy(response);
        return rc;
    }

    /* Parse response */
    eb_rpc_reader reader;
    eb_rpc_reader_init(&reader, response->body, response->header.body_len);

    uint8_t status;
    eb_rpc_read_uint8(&reader, &status);

    if (status != RPC_STATUS_OK) {
        eb_rpc_msg_destroy(request);
        eb_rpc_msg_destroy(response);
        return EB_ERR_IO;
    }

    pthread_mutex_lock(&cluster->mutex);

    eb_rpc_read_uint64(&reader, &cluster->leader_id);

    uint32_t node_count;
    eb_rpc_read_uint32(&reader, &node_count);

    for (uint32_t i = 0; i < node_count; i++) {
        eb_cluster_node node = {0};
        eb_rpc_read_uint64(&reader, &node.id);
        eb_rpc_read_string(&reader, node.name, sizeof(node.name));
        eb_rpc_read_string(&reader, node.addr, sizeof(node.addr));

        uint16_t port;
        eb_rpc_read_uint16(&reader, &port);
        node.rpc_port = port;
        eb_rpc_read_uint16(&reader, &port);
        node.raft_port = port;

        uint32_t roles;
        eb_rpc_read_uint32(&reader, &roles);
        node.roles = roles;

        uint8_t state;
        eb_rpc_read_uint8(&reader, &state);
        node.state = (eb_cluster_node_state)state;

        node.last_heartbeat = cluster_now_ms();
        node.generation = 1;

        if (node.id != cluster->self.id && !find_node(cluster, node.id)) {
            add_node(cluster, &node);
        }
    }

    cluster->self.state = CLUSTER_NODE_ACTIVE;
    cluster->topology_version++;

    pthread_mutex_unlock(&cluster->mutex);

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    return EB_OK;
}

int eb_cluster_leave(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);
    cluster->self.state = CLUSTER_NODE_LEAVING;
    pthread_mutex_unlock(&cluster->mutex);

    /* Notify other nodes */
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_LEAVE_REQ, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_LEAVE_RESP, false);

    eb_rpc_write_uint64(request, cluster->self.id);

    pthread_mutex_lock(&cluster->mutex);
    for (int i = 0; i < cluster->node_count; i++) {
        eb_cluster_node *node = &cluster->nodes[i];
        if (node->id == cluster->self.id) continue;
        if (node->state != CLUSTER_NODE_ACTIVE) continue;

        pthread_mutex_unlock(&cluster->mutex);
        eb_rpc_client_call(cluster->rpc_client, node->addr, node->rpc_port,
                            request, response);
        pthread_mutex_lock(&cluster->mutex);
    }
    pthread_mutex_unlock(&cluster->mutex);

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);

    pthread_mutex_lock(&cluster->mutex);
    cluster->self.state = CLUSTER_NODE_LEFT;
    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

int eb_cluster_bootstrap(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    cluster->self.state = CLUSTER_NODE_ACTIVE;
    cluster->leader_id = cluster->self.id;
    cluster->is_leader = true;
    cluster->topology_version = 1;

    fire_event(cluster, CLUSTER_EVENT_LEADER_CHANGED, 0, cluster->self.id);

    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* ============================================================================
 * Node Management
 * ============================================================================ */

eb_cluster_node *eb_cluster_get_node(eb_cluster *cluster, uint64_t node_id) {
    if (!cluster) return NULL;

    pthread_mutex_lock(&cluster->mutex);
    eb_cluster_node *node = find_node(cluster, node_id);
    pthread_mutex_unlock(&cluster->mutex);

    return node;
}

int eb_cluster_get_nodes(eb_cluster *cluster, eb_cluster_node **nodes,
                         int *count) {
    if (!cluster || !nodes || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    *nodes = malloc(cluster->node_count * sizeof(eb_cluster_node));
    if (!*nodes) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOMEM;
    }

    memcpy(*nodes, cluster->nodes, cluster->node_count * sizeof(eb_cluster_node));
    *count = cluster->node_count;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_get_active_nodes(eb_cluster *cluster, eb_cluster_node **nodes,
                                int *count) {
    if (!cluster || !nodes || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    /* Count active nodes */
    int active = 0;
    for (int i = 0; i < cluster->node_count; i++) {
        if (cluster->nodes[i].state == CLUSTER_NODE_ACTIVE) {
            active++;
        }
    }

    *nodes = malloc(active * sizeof(eb_cluster_node));
    if (!*nodes) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOMEM;
    }

    int idx = 0;
    for (int i = 0; i < cluster->node_count; i++) {
        if (cluster->nodes[i].state == CLUSTER_NODE_ACTIVE) {
            (*nodes)[idx++] = cluster->nodes[i];
        }
    }
    *count = active;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_get_nodes_by_role(eb_cluster *cluster, eb_cluster_node_role role,
                                 eb_cluster_node **nodes, int *count) {
    if (!cluster || !nodes || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    /* Count matching nodes */
    int matching = 0;
    for (int i = 0; i < cluster->node_count; i++) {
        if ((cluster->nodes[i].roles & role) &&
            cluster->nodes[i].state == CLUSTER_NODE_ACTIVE) {
            matching++;
        }
    }

    *nodes = malloc(matching * sizeof(eb_cluster_node));
    if (!*nodes) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOMEM;
    }

    int idx = 0;
    for (int i = 0; i < cluster->node_count; i++) {
        if ((cluster->nodes[i].roles & role) &&
            cluster->nodes[i].state == CLUSTER_NODE_ACTIVE) {
            (*nodes)[idx++] = cluster->nodes[i];
        }
    }
    *count = matching;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_update_node_state(eb_cluster *cluster, uint64_t node_id,
                                 eb_cluster_node_state state) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, node_id);
    if (!node) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOTFOUND;
    }

    node->state = state;
    cluster->topology_version++;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_update_metrics(eb_cluster *cluster, uint32_t load,
                              uint64_t storage_used) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);
    cluster->self.load = load;
    cluster->self.storage_used = storage_used;
    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* ============================================================================
 * Leader Election
 * ============================================================================ */

uint64_t eb_cluster_get_leader(eb_cluster *cluster) {
    if (!cluster) return 0;

    pthread_mutex_lock(&cluster->mutex);
    uint64_t leader = cluster->leader_id;
    pthread_mutex_unlock(&cluster->mutex);

    return leader;
}

bool eb_cluster_is_leader(eb_cluster *cluster) {
    if (!cluster) return false;

    pthread_mutex_lock(&cluster->mutex);
    bool is_leader = cluster->is_leader;
    pthread_mutex_unlock(&cluster->mutex);

    return is_leader;
}

int eb_cluster_wait_leader(eb_cluster *cluster, int timeout_ms) {
    if (!cluster) return EB_ERR_INVALID;

    uint64_t start = cluster_now_ms();

    while (true) {
        pthread_mutex_lock(&cluster->mutex);
        if (cluster->leader_id != 0) {
            pthread_mutex_unlock(&cluster->mutex);
            return EB_OK;
        }
        pthread_mutex_unlock(&cluster->mutex);

        if (timeout_ms > 0 && (int)(cluster_now_ms() - start) >= timeout_ms) {
            return EB_ERR_TIMEOUT;
        }

        usleep(100000);  /* 100ms */
    }
}

int eb_cluster_step_down(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    if (!cluster->is_leader) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_OK;
    }

    cluster->is_leader = false;
    cluster->leader_id = 0;

    fire_event(cluster, CLUSTER_EVENT_LEADER_CHANGED, cluster->self.id, 0);

    pthread_mutex_unlock(&cluster->mutex);

    return EB_OK;
}

/* ============================================================================
 * Topology
 * ============================================================================ */

eb_cluster_topology *eb_cluster_get_topology(eb_cluster *cluster) {
    if (!cluster) return NULL;

    eb_cluster_topology *topo = calloc(1, sizeof(eb_cluster_topology));
    if (!topo) return NULL;

    pthread_mutex_lock(&cluster->mutex);

    topo->nodes = malloc(cluster->node_count * sizeof(eb_cluster_node));
    if (!topo->nodes) {
        pthread_mutex_unlock(&cluster->mutex);
        free(topo);
        return NULL;
    }

    memcpy(topo->nodes, cluster->nodes,
           cluster->node_count * sizeof(eb_cluster_node));
    topo->node_count = cluster->node_count;
    topo->leader_id = cluster->leader_id;
    topo->version = cluster->topology_version;

    pthread_mutex_unlock(&cluster->mutex);

    return topo;
}

void eb_cluster_topology_free(eb_cluster_topology *topo) {
    if (!topo) return;
    free(topo->nodes);
    free(topo);
}

uint64_t eb_cluster_get_topology_version(eb_cluster *cluster) {
    if (!cluster) return 0;

    pthread_mutex_lock(&cluster->mutex);
    uint64_t version = cluster->topology_version;
    pthread_mutex_unlock(&cluster->mutex);

    return version;
}

/* ============================================================================
 * Shard Assignment
 * ============================================================================ */

int eb_cluster_assign_shard(eb_cluster *cluster, uint64_t node_id,
                            uint32_t shard_id) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, node_id);
    if (!node) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOTFOUND;
    }

    /* Check if already assigned */
    for (int i = 0; i < node->shard_count; i++) {
        if (node->shard_ids[i] == shard_id) {
            pthread_mutex_unlock(&cluster->mutex);
            return EB_OK;
        }
    }

    /* Grow array if needed */
    if (node->shard_count >= node->shard_capacity) {
        int new_cap = node->shard_capacity == 0 ? 8 : node->shard_capacity * 2;
        uint32_t *new_ids = realloc(node->shard_ids, new_cap * sizeof(uint32_t));
        if (!new_ids) {
            pthread_mutex_unlock(&cluster->mutex);
            return EB_ERR_NOMEM;
        }
        node->shard_ids = new_ids;
        node->shard_capacity = new_cap;
    }

    node->shard_ids[node->shard_count++] = shard_id;
    cluster->topology_version++;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_unassign_shard(eb_cluster *cluster, uint64_t node_id,
                              uint32_t shard_id) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, node_id);
    if (!node) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOTFOUND;
    }

    for (int i = 0; i < node->shard_count; i++) {
        if (node->shard_ids[i] == shard_id) {
            /* Move last to this slot */
            node->shard_ids[i] = node->shard_ids[--node->shard_count];
            cluster->topology_version++;
            pthread_mutex_unlock(&cluster->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&cluster->mutex);
    return EB_ERR_NOTFOUND;
}

uint64_t eb_cluster_get_shard_node(eb_cluster *cluster, uint32_t shard_id) {
    if (!cluster) return 0;

    pthread_mutex_lock(&cluster->mutex);

    for (int i = 0; i < cluster->node_count; i++) {
        eb_cluster_node *node = &cluster->nodes[i];
        for (int j = 0; j < node->shard_count; j++) {
            if (node->shard_ids[j] == shard_id) {
                pthread_mutex_unlock(&cluster->mutex);
                return node->id;
            }
        }
    }

    pthread_mutex_unlock(&cluster->mutex);
    return 0;
}

int eb_cluster_get_node_shards(eb_cluster *cluster, uint64_t node_id,
                               uint32_t **shard_ids, int *count) {
    if (!cluster || !shard_ids || !count) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, node_id);
    if (!node) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (node->shard_count == 0) {
        *shard_ids = NULL;
        *count = 0;
        pthread_mutex_unlock(&cluster->mutex);
        return EB_OK;
    }

    *shard_ids = malloc(node->shard_count * sizeof(uint32_t));
    if (!*shard_ids) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOMEM;
    }

    memcpy(*shard_ids, node->shard_ids, node->shard_count * sizeof(uint32_t));
    *count = node->shard_count;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

/* ============================================================================
 * Health Monitoring
 * ============================================================================ */

int eb_cluster_suspect_node(eb_cluster *cluster, uint64_t node_id) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    eb_cluster_node *node = find_node(cluster, node_id);
    if (!node) {
        pthread_mutex_unlock(&cluster->mutex);
        return EB_ERR_NOTFOUND;
    }

    if (node->state == CLUSTER_NODE_ACTIVE) {
        node->state = CLUSTER_NODE_SUSPECT;
        node->suspicion_count++;
        fire_event(cluster, CLUSTER_EVENT_NODE_SUSPECT, node_id, 0);
    }

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_refute_suspect(eb_cluster *cluster) {
    if (!cluster) return EB_ERR_INVALID;

    pthread_mutex_lock(&cluster->mutex);

    cluster->self.generation++;
    cluster->self.state = CLUSTER_NODE_ACTIVE;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}

int eb_cluster_get_health(eb_cluster *cluster, eb_cluster_health *health) {
    if (!cluster || !health) return EB_ERR_INVALID;

    memset(health, 0, sizeof(eb_cluster_health));

    pthread_mutex_lock(&cluster->mutex);

    health->total_nodes = cluster->node_count;
    health->has_leader = cluster->leader_id != 0;

    for (int i = 0; i < cluster->node_count; i++) {
        switch (cluster->nodes[i].state) {
            case CLUSTER_NODE_ACTIVE:
                health->active_nodes++;
                break;
            case CLUSTER_NODE_SUSPECT:
                health->suspect_nodes++;
                break;
            case CLUSTER_NODE_DEAD:
                health->dead_nodes++;
                break;
            default:
                break;
        }
    }

    /* Cluster is healthy if majority is active and we have a leader */
    int majority = (cluster->node_count / 2) + 1;
    health->is_healthy = health->has_leader &&
                         health->active_nodes >= majority;

    pthread_mutex_unlock(&cluster->mutex);
    return EB_OK;
}
