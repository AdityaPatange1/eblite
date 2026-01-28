/*
 * EBLite - RPC Layer
 *
 * Binary RPC protocol for distributed communication:
 * - TCP-based transport
 * - Connection pooling
 * - Request/response multiplexing
 * - Retry with exponential backoff
 */

#ifndef EBLITE_DISTRIBUTED_RPC_H
#define EBLITE_DISTRIBUTED_RPC_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_rpc_server eb_rpc_server;
typedef struct eb_rpc_client eb_rpc_client;
typedef struct eb_rpc_conn eb_rpc_conn;
typedef struct eb_rpc_conn_pool eb_rpc_conn_pool;

/* Maximum message size (16MB) */
#define EB_RPC_MAX_MSG_SIZE     (16 * 1024 * 1024)

/* Default configuration */
#define EB_RPC_DEFAULT_PORT         5432
#define EB_RPC_DEFAULT_BACKLOG      128
#define EB_RPC_DEFAULT_TIMEOUT      5000    /* ms */
#define EB_RPC_DEFAULT_POOL_SIZE    10
#define EB_RPC_MAX_RETRIES          3
#define EB_RPC_RETRY_BASE_MS        100

/* RPC message types */
typedef enum eb_rpc_msg_type {
    /* Control messages */
    RPC_MSG_PING            = 0x01,
    RPC_MSG_PONG            = 0x02,
    RPC_MSG_HANDSHAKE       = 0x03,
    RPC_MSG_HANDSHAKE_ACK   = 0x04,
    RPC_MSG_CLOSE           = 0x05,

    /* Raft messages */
    RPC_MSG_VOTE_REQ        = 0x10,
    RPC_MSG_VOTE_RESP       = 0x11,
    RPC_MSG_APPEND_REQ      = 0x12,
    RPC_MSG_APPEND_RESP     = 0x13,
    RPC_MSG_SNAPSHOT_REQ    = 0x14,
    RPC_MSG_SNAPSHOT_RESP   = 0x15,

    /* Cluster messages */
    RPC_MSG_JOIN_REQ        = 0x20,
    RPC_MSG_JOIN_RESP       = 0x21,
    RPC_MSG_LEAVE_REQ       = 0x22,
    RPC_MSG_LEAVE_RESP      = 0x23,
    RPC_MSG_GOSSIP          = 0x24,
    RPC_MSG_HEARTBEAT       = 0x25,

    /* Query messages */
    RPC_MSG_QUERY_REQ       = 0x30,
    RPC_MSG_QUERY_RESP      = 0x31,
    RPC_MSG_EXEC_REQ        = 0x32,
    RPC_MSG_EXEC_RESP       = 0x33,
    RPC_MSG_FORWARD_REQ     = 0x34,
    RPC_MSG_FORWARD_RESP    = 0x35,

    /* Shard messages */
    RPC_MSG_SHARD_REQ       = 0x40,
    RPC_MSG_SHARD_RESP      = 0x41,
    RPC_MSG_MIGRATE_REQ     = 0x42,
    RPC_MSG_MIGRATE_RESP    = 0x43,
    RPC_MSG_SPLIT_REQ       = 0x44,
    RPC_MSG_SPLIT_RESP      = 0x45,

    /* Distributed transaction messages */
    RPC_MSG_PREPARE_REQ     = 0x50,
    RPC_MSG_PREPARE_RESP    = 0x51,
    RPC_MSG_COMMIT_REQ      = 0x52,
    RPC_MSG_COMMIT_RESP     = 0x53,
    RPC_MSG_ABORT_REQ       = 0x54,
    RPC_MSG_ABORT_RESP      = 0x55,

    /* Replication messages */
    RPC_MSG_SYNC_REQ        = 0x60,
    RPC_MSG_SYNC_RESP       = 0x61,
    RPC_MSG_REPLICATE_REQ   = 0x62,
    RPC_MSG_REPLICATE_RESP  = 0x63,
} eb_rpc_msg_type;

/* RPC status codes */
typedef enum eb_rpc_status {
    RPC_STATUS_OK           = 0,
    RPC_STATUS_ERROR        = 1,
    RPC_STATUS_TIMEOUT      = 2,
    RPC_STATUS_NOT_LEADER   = 3,
    RPC_STATUS_NOT_FOUND    = 4,
    RPC_STATUS_REDIRECT     = 5,
    RPC_STATUS_BUSY         = 6,
    RPC_STATUS_CLOSED       = 7,
} eb_rpc_status;

/* Wire protocol header (16 bytes) */
typedef struct eb_rpc_header {
    uint32_t magic;             /* Magic number: 0xEBDB */
    uint8_t version;            /* Protocol version */
    uint8_t type;               /* Message type */
    uint16_t flags;             /* Message flags */
    uint32_t request_id;        /* Request ID for matching */
    uint32_t body_len;          /* Body length */
} __attribute__((packed)) eb_rpc_header;

#define EB_RPC_MAGIC        0xEBDB
#define EB_RPC_VERSION      1

/* Header flags */
#define RPC_FLAG_REQUEST    0x0001  /* Is a request (vs response) */
#define RPC_FLAG_COMPRESS   0x0002  /* Body is compressed */
#define RPC_FLAG_ENCRYPT    0x0004  /* Body is encrypted */
#define RPC_FLAG_URGENT     0x0008  /* High priority message */

/* RPC message */
typedef struct eb_rpc_msg {
    eb_rpc_header header;
    uint8_t *body;
    size_t body_capacity;       /* For reuse */
} eb_rpc_msg;

/* Connection state */
typedef enum eb_rpc_conn_state {
    RPC_CONN_DISCONNECTED,
    RPC_CONN_CONNECTING,
    RPC_CONN_CONNECTED,
    RPC_CONN_CLOSING,
} eb_rpc_conn_state;

/* Connection */
struct eb_rpc_conn {
    int sock;
    eb_rpc_conn_state state;

    /* Remote info */
    char remote_addr[64];
    uint16_t remote_port;
    uint64_t remote_node_id;

    /* Buffers */
    uint8_t *recv_buf;
    size_t recv_len;
    size_t recv_capacity;

    uint8_t *send_buf;
    size_t send_len;
    size_t send_capacity;

    /* Request tracking */
    uint32_t next_request_id;
    struct {
        uint32_t request_id;
        eb_rpc_msg *response;
        pthread_cond_t cond;
        bool completed;
    } pending_requests[64];
    int pending_count;

    /* Threading */
    pthread_mutex_t mutex;
    uint64_t last_activity;

    /* Statistics */
    uint64_t bytes_sent;
    uint64_t bytes_recv;
    uint64_t messages_sent;
    uint64_t messages_recv;
};

/* Connection pool */
struct eb_rpc_conn_pool {
    char host[64];
    uint16_t port;

    eb_rpc_conn **conns;
    int capacity;
    int count;
    int next_index;             /* Round-robin */

    pthread_mutex_t mutex;
    bool closed;
};

/* RPC handler callback */
typedef int (*eb_rpc_handler)(void *ctx, eb_rpc_conn *conn,
                               eb_rpc_msg *request, eb_rpc_msg *response);

/* Handler registration */
typedef struct eb_rpc_handler_entry {
    eb_rpc_msg_type type;
    eb_rpc_handler handler;
} eb_rpc_handler_entry;

/* Server configuration */
typedef struct eb_rpc_server_config {
    char bind_addr[64];
    uint16_t port;
    int backlog;
    int max_connections;
    int recv_buffer_size;
    int send_buffer_size;
    int read_timeout_ms;
    int write_timeout_ms;
} eb_rpc_server_config;

/* Server */
struct eb_rpc_server {
    eb_rpc_server_config config;
    int listen_sock;

    /* Handlers */
    eb_rpc_handler_entry *handlers;
    int handler_count;
    void *handler_ctx;

    /* Connections */
    eb_rpc_conn **conns;
    int conn_count;
    int conn_capacity;

    /* Threading */
    pthread_mutex_t mutex;
    pthread_t accept_thread;
    pthread_t *worker_threads;
    int worker_count;
    bool running;

    /* Statistics */
    uint64_t total_connections;
    uint64_t active_connections;
    uint64_t total_requests;
};

/* Client configuration */
typedef struct eb_rpc_client_config {
    int connect_timeout_ms;
    int request_timeout_ms;
    int pool_size;
    int max_retries;
    int retry_base_ms;
} eb_rpc_client_config;

/* Client */
struct eb_rpc_client {
    eb_rpc_client_config config;

    /* Connection pools (by host:port) */
    eb_rpc_conn_pool **pools;
    int pool_count;
    int pool_capacity;

    pthread_mutex_t mutex;
    bool closed;
};

/* ============================================================================
 * Message API
 * ============================================================================ */

/* Create/destroy messages */
eb_rpc_msg *eb_rpc_msg_create(eb_rpc_msg_type type, bool is_request);
void eb_rpc_msg_destroy(eb_rpc_msg *msg);
void eb_rpc_msg_reset(eb_rpc_msg *msg);

/* Set message body */
int eb_rpc_msg_set_body(eb_rpc_msg *msg, const uint8_t *data, size_t len);
int eb_rpc_msg_append_body(eb_rpc_msg *msg, const uint8_t *data, size_t len);

/* Serialization helpers */
int eb_rpc_write_uint8(eb_rpc_msg *msg, uint8_t val);
int eb_rpc_write_uint16(eb_rpc_msg *msg, uint16_t val);
int eb_rpc_write_uint32(eb_rpc_msg *msg, uint32_t val);
int eb_rpc_write_uint64(eb_rpc_msg *msg, uint64_t val);
int eb_rpc_write_string(eb_rpc_msg *msg, const char *str);
int eb_rpc_write_bytes(eb_rpc_msg *msg, const uint8_t *data, size_t len);

/* Deserialization helpers */
typedef struct eb_rpc_reader {
    const uint8_t *data;
    size_t len;
    size_t pos;
} eb_rpc_reader;

void eb_rpc_reader_init(eb_rpc_reader *r, const uint8_t *data, size_t len);
int eb_rpc_read_uint8(eb_rpc_reader *r, uint8_t *val);
int eb_rpc_read_uint16(eb_rpc_reader *r, uint16_t *val);
int eb_rpc_read_uint32(eb_rpc_reader *r, uint32_t *val);
int eb_rpc_read_uint64(eb_rpc_reader *r, uint64_t *val);
int eb_rpc_read_string(eb_rpc_reader *r, char *buf, size_t buf_len);
int eb_rpc_read_bytes(eb_rpc_reader *r, uint8_t *buf, size_t *len);

/* ============================================================================
 * Connection API
 * ============================================================================ */

/* Create/destroy connections */
eb_rpc_conn *eb_rpc_conn_create(void);
void eb_rpc_conn_destroy(eb_rpc_conn *conn);

/* Connect to remote */
int eb_rpc_conn_connect(eb_rpc_conn *conn, const char *host, uint16_t port,
                        int timeout_ms);
int eb_rpc_conn_close(eb_rpc_conn *conn);

/* Send/receive messages */
int eb_rpc_conn_send(eb_rpc_conn *conn, eb_rpc_msg *msg);
int eb_rpc_conn_recv(eb_rpc_conn *conn, eb_rpc_msg *msg, int timeout_ms);

/* Request/response (blocking) */
int eb_rpc_conn_call(eb_rpc_conn *conn, eb_rpc_msg *request,
                     eb_rpc_msg *response, int timeout_ms);

/* Connection state */
bool eb_rpc_conn_is_connected(eb_rpc_conn *conn);
const char *eb_rpc_conn_remote_addr(eb_rpc_conn *conn);

/* ============================================================================
 * Connection Pool API
 * ============================================================================ */

eb_rpc_conn_pool *eb_rpc_pool_create(const char *host, uint16_t port, int size);
void eb_rpc_pool_destroy(eb_rpc_conn_pool *pool);

eb_rpc_conn *eb_rpc_pool_get(eb_rpc_conn_pool *pool, int timeout_ms);
void eb_rpc_pool_put(eb_rpc_conn_pool *pool, eb_rpc_conn *conn);

/* ============================================================================
 * Server API
 * ============================================================================ */

eb_rpc_server *eb_rpc_server_create(eb_rpc_server_config *config);
void eb_rpc_server_destroy(eb_rpc_server *server);

int eb_rpc_server_start(eb_rpc_server *server);
int eb_rpc_server_stop(eb_rpc_server *server);

/* Register handlers */
int eb_rpc_server_register(eb_rpc_server *server, eb_rpc_msg_type type,
                           eb_rpc_handler handler);
void eb_rpc_server_set_context(eb_rpc_server *server, void *ctx);

/* ============================================================================
 * Client API
 * ============================================================================ */

eb_rpc_client *eb_rpc_client_create(eb_rpc_client_config *config);
void eb_rpc_client_destroy(eb_rpc_client *client);

/* Send request and get response */
int eb_rpc_client_call(eb_rpc_client *client, const char *host, uint16_t port,
                       eb_rpc_msg *request, eb_rpc_msg *response);

/* Send without waiting for response */
int eb_rpc_client_send(eb_rpc_client *client, const char *host, uint16_t port,
                       eb_rpc_msg *msg);

/* Close connection to host */
int eb_rpc_client_close_host(eb_rpc_client *client, const char *host,
                             uint16_t port);

/* ============================================================================
 * Utilities
 * ============================================================================ */

const char *eb_rpc_msg_type_name(eb_rpc_msg_type type);
const char *eb_rpc_status_name(eb_rpc_status status);
uint64_t eb_rpc_now_ms(void);

#endif /* EBLITE_DISTRIBUTED_RPC_H */
