/*
 * EBLite - RPC Layer Implementation
 */

#include "rpc.h"
#include "../core/error.h"
#include "../core/memory.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

/* ============================================================================
 * Utilities
 * ============================================================================ */

uint64_t eb_rpc_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

const char *eb_rpc_msg_type_name(eb_rpc_msg_type type) {
    switch (type) {
        case RPC_MSG_PING:          return "PING";
        case RPC_MSG_PONG:          return "PONG";
        case RPC_MSG_HANDSHAKE:     return "HANDSHAKE";
        case RPC_MSG_HANDSHAKE_ACK: return "HANDSHAKE_ACK";
        case RPC_MSG_CLOSE:         return "CLOSE";
        case RPC_MSG_VOTE_REQ:      return "VOTE_REQ";
        case RPC_MSG_VOTE_RESP:     return "VOTE_RESP";
        case RPC_MSG_APPEND_REQ:    return "APPEND_REQ";
        case RPC_MSG_APPEND_RESP:   return "APPEND_RESP";
        case RPC_MSG_SNAPSHOT_REQ:  return "SNAPSHOT_REQ";
        case RPC_MSG_SNAPSHOT_RESP: return "SNAPSHOT_RESP";
        case RPC_MSG_JOIN_REQ:      return "JOIN_REQ";
        case RPC_MSG_JOIN_RESP:     return "JOIN_RESP";
        case RPC_MSG_LEAVE_REQ:     return "LEAVE_REQ";
        case RPC_MSG_LEAVE_RESP:    return "LEAVE_RESP";
        case RPC_MSG_GOSSIP:        return "GOSSIP";
        case RPC_MSG_HEARTBEAT:     return "HEARTBEAT";
        case RPC_MSG_QUERY_REQ:     return "QUERY_REQ";
        case RPC_MSG_QUERY_RESP:    return "QUERY_RESP";
        case RPC_MSG_EXEC_REQ:      return "EXEC_REQ";
        case RPC_MSG_EXEC_RESP:     return "EXEC_RESP";
        case RPC_MSG_FORWARD_REQ:   return "FORWARD_REQ";
        case RPC_MSG_FORWARD_RESP:  return "FORWARD_RESP";
        case RPC_MSG_SHARD_REQ:     return "SHARD_REQ";
        case RPC_MSG_SHARD_RESP:    return "SHARD_RESP";
        case RPC_MSG_MIGRATE_REQ:   return "MIGRATE_REQ";
        case RPC_MSG_MIGRATE_RESP:  return "MIGRATE_RESP";
        case RPC_MSG_SPLIT_REQ:     return "SPLIT_REQ";
        case RPC_MSG_SPLIT_RESP:    return "SPLIT_RESP";
        case RPC_MSG_PREPARE_REQ:   return "PREPARE_REQ";
        case RPC_MSG_PREPARE_RESP:  return "PREPARE_RESP";
        case RPC_MSG_COMMIT_REQ:    return "COMMIT_REQ";
        case RPC_MSG_COMMIT_RESP:   return "COMMIT_RESP";
        case RPC_MSG_ABORT_REQ:     return "ABORT_REQ";
        case RPC_MSG_ABORT_RESP:    return "ABORT_RESP";
        case RPC_MSG_SYNC_REQ:      return "SYNC_REQ";
        case RPC_MSG_SYNC_RESP:     return "SYNC_RESP";
        case RPC_MSG_REPLICATE_REQ: return "REPLICATE_REQ";
        case RPC_MSG_REPLICATE_RESP: return "REPLICATE_RESP";
        default:                     return "UNKNOWN";
    }
}

const char *eb_rpc_status_name(eb_rpc_status status) {
    switch (status) {
        case RPC_STATUS_OK:         return "OK";
        case RPC_STATUS_ERROR:      return "ERROR";
        case RPC_STATUS_TIMEOUT:    return "TIMEOUT";
        case RPC_STATUS_NOT_LEADER: return "NOT_LEADER";
        case RPC_STATUS_NOT_FOUND:  return "NOT_FOUND";
        case RPC_STATUS_REDIRECT:   return "REDIRECT";
        case RPC_STATUS_BUSY:       return "BUSY";
        case RPC_STATUS_CLOSED:     return "CLOSED";
        default:                    return "UNKNOWN";
    }
}

/* Set socket to non-blocking mode */
static int set_nonblocking(int sock) {
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK);
}

/* Set TCP_NODELAY */
static int set_nodelay(int sock) {
    int flag = 1;
    return setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
}

/* Set SO_KEEPALIVE */
static int set_keepalive(int sock) {
    int flag = 1;
    return setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &flag, sizeof(flag));
}

/* ============================================================================
 * Message API
 * ============================================================================ */

eb_rpc_msg *eb_rpc_msg_create(eb_rpc_msg_type type, bool is_request) {
    eb_rpc_msg *msg = calloc(1, sizeof(eb_rpc_msg));
    if (!msg) return NULL;

    msg->header.magic = EB_RPC_MAGIC;
    msg->header.version = EB_RPC_VERSION;
    msg->header.type = (uint8_t)type;
    msg->header.flags = is_request ? RPC_FLAG_REQUEST : 0;
    msg->header.body_len = 0;

    /* Initial body capacity */
    msg->body_capacity = 256;
    msg->body = malloc(msg->body_capacity);
    if (!msg->body) {
        free(msg);
        return NULL;
    }

    return msg;
}

void eb_rpc_msg_destroy(eb_rpc_msg *msg) {
    if (!msg) return;
    free(msg->body);
    free(msg);
}

void eb_rpc_msg_reset(eb_rpc_msg *msg) {
    if (!msg) return;
    msg->header.body_len = 0;
    msg->header.request_id = 0;
}

int eb_rpc_msg_set_body(eb_rpc_msg *msg, const uint8_t *data, size_t len) {
    if (!msg) return EB_ERR_INVALID;

    if (len > msg->body_capacity) {
        size_t new_cap = len + 256;
        uint8_t *new_body = realloc(msg->body, new_cap);
        if (!new_body) return EB_ERR_NOMEM;
        msg->body = new_body;
        msg->body_capacity = new_cap;
    }

    if (data && len > 0) {
        memcpy(msg->body, data, len);
    }
    msg->header.body_len = (uint32_t)len;
    return EB_OK;
}

int eb_rpc_msg_append_body(eb_rpc_msg *msg, const uint8_t *data, size_t len) {
    if (!msg) return EB_ERR_INVALID;
    if (!data || len == 0) return EB_OK;

    size_t new_len = msg->header.body_len + len;
    if (new_len > msg->body_capacity) {
        size_t new_cap = new_len * 2;
        uint8_t *new_body = realloc(msg->body, new_cap);
        if (!new_body) return EB_ERR_NOMEM;
        msg->body = new_body;
        msg->body_capacity = new_cap;
    }

    memcpy(msg->body + msg->header.body_len, data, len);
    msg->header.body_len = (uint32_t)new_len;
    return EB_OK;
}

/* Serialization helpers */
int eb_rpc_write_uint8(eb_rpc_msg *msg, uint8_t val) {
    return eb_rpc_msg_append_body(msg, &val, 1);
}

int eb_rpc_write_uint16(eb_rpc_msg *msg, uint16_t val) {
    uint8_t buf[2];
    buf[0] = (val >> 8) & 0xFF;
    buf[1] = val & 0xFF;
    return eb_rpc_msg_append_body(msg, buf, 2);
}

int eb_rpc_write_uint32(eb_rpc_msg *msg, uint32_t val) {
    uint8_t buf[4];
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >> 8) & 0xFF;
    buf[3] = val & 0xFF;
    return eb_rpc_msg_append_body(msg, buf, 4);
}

int eb_rpc_write_uint64(eb_rpc_msg *msg, uint64_t val) {
    uint8_t buf[8];
    buf[0] = (val >> 56) & 0xFF;
    buf[1] = (val >> 48) & 0xFF;
    buf[2] = (val >> 40) & 0xFF;
    buf[3] = (val >> 32) & 0xFF;
    buf[4] = (val >> 24) & 0xFF;
    buf[5] = (val >> 16) & 0xFF;
    buf[6] = (val >> 8) & 0xFF;
    buf[7] = val & 0xFF;
    return eb_rpc_msg_append_body(msg, buf, 8);
}

int eb_rpc_write_string(eb_rpc_msg *msg, const char *str) {
    if (!str) {
        return eb_rpc_write_uint32(msg, 0);
    }
    uint32_t len = (uint32_t)strlen(str);
    int rc = eb_rpc_write_uint32(msg, len);
    if (rc != EB_OK) return rc;
    return eb_rpc_msg_append_body(msg, (const uint8_t *)str, len);
}

int eb_rpc_write_bytes(eb_rpc_msg *msg, const uint8_t *data, size_t len) {
    int rc = eb_rpc_write_uint32(msg, (uint32_t)len);
    if (rc != EB_OK) return rc;
    if (len > 0) {
        return eb_rpc_msg_append_body(msg, data, len);
    }
    return EB_OK;
}

/* Deserialization helpers */
void eb_rpc_reader_init(eb_rpc_reader *r, const uint8_t *data, size_t len) {
    r->data = data;
    r->len = len;
    r->pos = 0;
}

int eb_rpc_read_uint8(eb_rpc_reader *r, uint8_t *val) {
    if (r->pos + 1 > r->len) return EB_ERR_INVALID;
    *val = r->data[r->pos++];
    return EB_OK;
}

int eb_rpc_read_uint16(eb_rpc_reader *r, uint16_t *val) {
    if (r->pos + 2 > r->len) return EB_ERR_INVALID;
    *val = ((uint16_t)r->data[r->pos] << 8) |
           ((uint16_t)r->data[r->pos + 1]);
    r->pos += 2;
    return EB_OK;
}

int eb_rpc_read_uint32(eb_rpc_reader *r, uint32_t *val) {
    if (r->pos + 4 > r->len) return EB_ERR_INVALID;
    *val = ((uint32_t)r->data[r->pos] << 24) |
           ((uint32_t)r->data[r->pos + 1] << 16) |
           ((uint32_t)r->data[r->pos + 2] << 8) |
           ((uint32_t)r->data[r->pos + 3]);
    r->pos += 4;
    return EB_OK;
}

int eb_rpc_read_uint64(eb_rpc_reader *r, uint64_t *val) {
    if (r->pos + 8 > r->len) return EB_ERR_INVALID;
    *val = ((uint64_t)r->data[r->pos] << 56) |
           ((uint64_t)r->data[r->pos + 1] << 48) |
           ((uint64_t)r->data[r->pos + 2] << 40) |
           ((uint64_t)r->data[r->pos + 3] << 32) |
           ((uint64_t)r->data[r->pos + 4] << 24) |
           ((uint64_t)r->data[r->pos + 5] << 16) |
           ((uint64_t)r->data[r->pos + 6] << 8) |
           ((uint64_t)r->data[r->pos + 7]);
    r->pos += 8;
    return EB_OK;
}

int eb_rpc_read_string(eb_rpc_reader *r, char *buf, size_t buf_len) {
    uint32_t len;
    int rc = eb_rpc_read_uint32(r, &len);
    if (rc != EB_OK) return rc;

    if (len >= buf_len) return EB_ERR_INVALID;
    if (r->pos + len > r->len) return EB_ERR_INVALID;

    memcpy(buf, r->data + r->pos, len);
    buf[len] = '\0';
    r->pos += len;
    return EB_OK;
}

int eb_rpc_read_bytes(eb_rpc_reader *r, uint8_t *buf, size_t *len) {
    uint32_t data_len;
    int rc = eb_rpc_read_uint32(r, &data_len);
    if (rc != EB_OK) return rc;

    if (data_len > *len) return EB_ERR_INVALID;
    if (r->pos + data_len > r->len) return EB_ERR_INVALID;

    memcpy(buf, r->data + r->pos, data_len);
    *len = data_len;
    r->pos += data_len;
    return EB_OK;
}

/* ============================================================================
 * Connection API
 * ============================================================================ */

eb_rpc_conn *eb_rpc_conn_create(void) {
    eb_rpc_conn *conn = calloc(1, sizeof(eb_rpc_conn));
    if (!conn) return NULL;

    conn->sock = -1;
    conn->state = RPC_CONN_DISCONNECTED;

    /* Allocate buffers */
    conn->recv_capacity = 16384;
    conn->recv_buf = malloc(conn->recv_capacity);
    if (!conn->recv_buf) {
        free(conn);
        return NULL;
    }

    conn->send_capacity = 16384;
    conn->send_buf = malloc(conn->send_capacity);
    if (!conn->send_buf) {
        free(conn->recv_buf);
        free(conn);
        return NULL;
    }

    pthread_mutex_init(&conn->mutex, NULL);

    /* Initialize pending request conditions */
    for (int i = 0; i < 64; i++) {
        pthread_cond_init(&conn->pending_requests[i].cond, NULL);
    }

    return conn;
}

void eb_rpc_conn_destroy(eb_rpc_conn *conn) {
    if (!conn) return;

    eb_rpc_conn_close(conn);

    for (int i = 0; i < 64; i++) {
        pthread_cond_destroy(&conn->pending_requests[i].cond);
    }

    pthread_mutex_destroy(&conn->mutex);
    free(conn->recv_buf);
    free(conn->send_buf);
    free(conn);
}

int eb_rpc_conn_connect(eb_rpc_conn *conn, const char *host, uint16_t port,
                        int timeout_ms) {
    if (!conn || !host) return EB_ERR_INVALID;

    pthread_mutex_lock(&conn->mutex);

    if (conn->state != RPC_CONN_DISCONNECTED) {
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_INVALID;
    }

    conn->state = RPC_CONN_CONNECTING;

    /* Resolve host */
    struct addrinfo hints = {0};
    struct addrinfo *result;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", port);

    int rc = getaddrinfo(host, port_str, &hints, &result);
    if (rc != 0) {
        conn->state = RPC_CONN_DISCONNECTED;
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_IO;
    }

    /* Create socket */
    conn->sock = socket(result->ai_family, result->ai_socktype,
                        result->ai_protocol);
    if (conn->sock < 0) {
        freeaddrinfo(result);
        conn->state = RPC_CONN_DISCONNECTED;
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_IO;
    }

    /* Set non-blocking for connect with timeout */
    set_nonblocking(conn->sock);
    set_nodelay(conn->sock);
    set_keepalive(conn->sock);

    /* Connect */
    rc = connect(conn->sock, result->ai_addr, result->ai_addrlen);
    if (rc < 0 && errno != EINPROGRESS) {
        close(conn->sock);
        conn->sock = -1;
        freeaddrinfo(result);
        conn->state = RPC_CONN_DISCONNECTED;
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_IO;
    }

    freeaddrinfo(result);

    /* Wait for connection with timeout */
    if (rc < 0) {
        struct pollfd pfd;
        pfd.fd = conn->sock;
        pfd.events = POLLOUT;

        int poll_rc = poll(&pfd, 1, timeout_ms);
        if (poll_rc <= 0) {
            close(conn->sock);
            conn->sock = -1;
            conn->state = RPC_CONN_DISCONNECTED;
            pthread_mutex_unlock(&conn->mutex);
            return poll_rc == 0 ? EB_ERR_TIMEOUT : EB_ERR_IO;
        }

        /* Check for connection error */
        int error = 0;
        socklen_t len = sizeof(error);
        getsockopt(conn->sock, SOL_SOCKET, SO_ERROR, &error, &len);
        if (error != 0) {
            close(conn->sock);
            conn->sock = -1;
            conn->state = RPC_CONN_DISCONNECTED;
            pthread_mutex_unlock(&conn->mutex);
            return EB_ERR_IO;
        }
    }

    /* Store remote info */
    snprintf(conn->remote_addr, sizeof(conn->remote_addr), "%s", host);
    conn->remote_port = port;
    conn->state = RPC_CONN_CONNECTED;
    conn->last_activity = eb_rpc_now_ms();

    pthread_mutex_unlock(&conn->mutex);
    return EB_OK;
}

int eb_rpc_conn_close(eb_rpc_conn *conn) {
    if (!conn) return EB_ERR_INVALID;

    pthread_mutex_lock(&conn->mutex);

    if (conn->sock >= 0) {
        close(conn->sock);
        conn->sock = -1;
    }

    conn->state = RPC_CONN_DISCONNECTED;
    conn->recv_len = 0;
    conn->send_len = 0;

    /* Wake up any waiting requests */
    for (int i = 0; i < conn->pending_count; i++) {
        conn->pending_requests[i].completed = true;
        pthread_cond_signal(&conn->pending_requests[i].cond);
    }
    conn->pending_count = 0;

    pthread_mutex_unlock(&conn->mutex);
    return EB_OK;
}

/* Send all data with timeout */
static int send_all(int sock, const uint8_t *data, size_t len, int timeout_ms) {
    size_t sent = 0;
    uint64_t start = eb_rpc_now_ms();

    while (sent < len) {
        int remaining = timeout_ms - (int)(eb_rpc_now_ms() - start);
        if (remaining <= 0) return EB_ERR_TIMEOUT;

        struct pollfd pfd = {.fd = sock, .events = POLLOUT};
        int rc = poll(&pfd, 1, remaining);
        if (rc <= 0) {
            return rc == 0 ? EB_ERR_TIMEOUT : EB_ERR_IO;
        }

        ssize_t n = send(sock, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return EB_ERR_IO;
        }
        sent += n;
    }

    return EB_OK;
}

/* Receive exact amount with timeout */
static int recv_exact(int sock, uint8_t *buf, size_t len, int timeout_ms) {
    size_t received = 0;
    uint64_t start = eb_rpc_now_ms();

    while (received < len) {
        int remaining = timeout_ms - (int)(eb_rpc_now_ms() - start);
        if (remaining <= 0) return EB_ERR_TIMEOUT;

        struct pollfd pfd = {.fd = sock, .events = POLLIN};
        int rc = poll(&pfd, 1, remaining);
        if (rc <= 0) {
            return rc == 0 ? EB_ERR_TIMEOUT : EB_ERR_IO;
        }

        ssize_t n = recv(sock, buf + received, len - received, 0);
        if (n <= 0) {
            if (n == 0) return EB_ERR_CLOSED;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return EB_ERR_IO;
        }
        received += n;
    }

    return EB_OK;
}

int eb_rpc_conn_send(eb_rpc_conn *conn, eb_rpc_msg *msg) {
    if (!conn || !msg) return EB_ERR_INVALID;

    pthread_mutex_lock(&conn->mutex);

    if (conn->state != RPC_CONN_CONNECTED) {
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_CLOSED;
    }

    /* Serialize header */
    uint8_t header_buf[16];
    header_buf[0] = (msg->header.magic >> 8) & 0xFF;
    header_buf[1] = msg->header.magic & 0xFF;
    header_buf[2] = msg->header.version;
    header_buf[3] = msg->header.type;
    header_buf[4] = (msg->header.flags >> 8) & 0xFF;
    header_buf[5] = msg->header.flags & 0xFF;
    header_buf[6] = (msg->header.request_id >> 24) & 0xFF;
    header_buf[7] = (msg->header.request_id >> 16) & 0xFF;
    header_buf[8] = (msg->header.request_id >> 8) & 0xFF;
    header_buf[9] = msg->header.request_id & 0xFF;
    header_buf[10] = (msg->header.body_len >> 24) & 0xFF;
    header_buf[11] = (msg->header.body_len >> 16) & 0xFF;
    header_buf[12] = (msg->header.body_len >> 8) & 0xFF;
    header_buf[13] = msg->header.body_len & 0xFF;
    header_buf[14] = 0;
    header_buf[15] = 0;

    /* Send header */
    int rc = send_all(conn->sock, header_buf, 16, 5000);
    if (rc != EB_OK) {
        pthread_mutex_unlock(&conn->mutex);
        return rc;
    }

    /* Send body */
    if (msg->header.body_len > 0) {
        rc = send_all(conn->sock, msg->body, msg->header.body_len, 5000);
        if (rc != EB_OK) {
            pthread_mutex_unlock(&conn->mutex);
            return rc;
        }
    }

    conn->bytes_sent += 16 + msg->header.body_len;
    conn->messages_sent++;
    conn->last_activity = eb_rpc_now_ms();

    pthread_mutex_unlock(&conn->mutex);
    return EB_OK;
}

int eb_rpc_conn_recv(eb_rpc_conn *conn, eb_rpc_msg *msg, int timeout_ms) {
    if (!conn || !msg) return EB_ERR_INVALID;

    pthread_mutex_lock(&conn->mutex);

    if (conn->state != RPC_CONN_CONNECTED) {
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_CLOSED;
    }

    /* Receive header */
    uint8_t header_buf[16];
    int rc = recv_exact(conn->sock, header_buf, 16, timeout_ms);
    if (rc != EB_OK) {
        pthread_mutex_unlock(&conn->mutex);
        return rc;
    }

    /* Parse header */
    msg->header.magic = ((uint16_t)header_buf[0] << 8) | header_buf[1];
    msg->header.version = header_buf[2];
    msg->header.type = header_buf[3];
    msg->header.flags = ((uint16_t)header_buf[4] << 8) | header_buf[5];
    msg->header.request_id = ((uint32_t)header_buf[6] << 24) |
                             ((uint32_t)header_buf[7] << 16) |
                             ((uint32_t)header_buf[8] << 8) |
                             header_buf[9];
    msg->header.body_len = ((uint32_t)header_buf[10] << 24) |
                           ((uint32_t)header_buf[11] << 16) |
                           ((uint32_t)header_buf[12] << 8) |
                           header_buf[13];

    /* Validate header */
    if (msg->header.magic != EB_RPC_MAGIC) {
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_CORRUPT;
    }

    if (msg->header.body_len > EB_RPC_MAX_MSG_SIZE) {
        pthread_mutex_unlock(&conn->mutex);
        return EB_ERR_INVALID;
    }

    /* Receive body */
    if (msg->header.body_len > 0) {
        if (msg->header.body_len > msg->body_capacity) {
            size_t new_cap = msg->header.body_len;
            uint8_t *new_body = realloc(msg->body, new_cap);
            if (!new_body) {
                pthread_mutex_unlock(&conn->mutex);
                return EB_ERR_NOMEM;
            }
            msg->body = new_body;
            msg->body_capacity = new_cap;
        }

        rc = recv_exact(conn->sock, msg->body, msg->header.body_len, timeout_ms);
        if (rc != EB_OK) {
            pthread_mutex_unlock(&conn->mutex);
            return rc;
        }
    }

    conn->bytes_recv += 16 + msg->header.body_len;
    conn->messages_recv++;
    conn->last_activity = eb_rpc_now_ms();

    pthread_mutex_unlock(&conn->mutex);
    return EB_OK;
}

int eb_rpc_conn_call(eb_rpc_conn *conn, eb_rpc_msg *request,
                     eb_rpc_msg *response, int timeout_ms) {
    if (!conn || !request || !response) return EB_ERR_INVALID;

    /* Assign request ID */
    pthread_mutex_lock(&conn->mutex);
    request->header.request_id = ++conn->next_request_id;
    pthread_mutex_unlock(&conn->mutex);

    /* Send request */
    int rc = eb_rpc_conn_send(conn, request);
    if (rc != EB_OK) return rc;

    /* Receive response */
    rc = eb_rpc_conn_recv(conn, response, timeout_ms);
    if (rc != EB_OK) return rc;

    /* Verify response matches request */
    if (response->header.request_id != request->header.request_id) {
        return EB_ERR_INVALID;
    }

    return EB_OK;
}

bool eb_rpc_conn_is_connected(eb_rpc_conn *conn) {
    if (!conn) return false;
    return conn->state == RPC_CONN_CONNECTED;
}

const char *eb_rpc_conn_remote_addr(eb_rpc_conn *conn) {
    if (!conn) return NULL;
    return conn->remote_addr;
}

/* ============================================================================
 * Connection Pool API
 * ============================================================================ */

eb_rpc_conn_pool *eb_rpc_pool_create(const char *host, uint16_t port, int size) {
    if (!host || size <= 0) return NULL;

    eb_rpc_conn_pool *pool = calloc(1, sizeof(eb_rpc_conn_pool));
    if (!pool) return NULL;

    snprintf(pool->host, sizeof(pool->host), "%s", host);
    pool->port = port;
    pool->capacity = size;

    pool->conns = calloc(size, sizeof(eb_rpc_conn *));
    if (!pool->conns) {
        free(pool);
        return NULL;
    }

    pthread_mutex_init(&pool->mutex, NULL);
    return pool;
}

void eb_rpc_pool_destroy(eb_rpc_conn_pool *pool) {
    if (!pool) return;

    pool->closed = true;

    pthread_mutex_lock(&pool->mutex);
    for (int i = 0; i < pool->count; i++) {
        eb_rpc_conn_destroy(pool->conns[i]);
    }
    pthread_mutex_unlock(&pool->mutex);

    pthread_mutex_destroy(&pool->mutex);
    free(pool->conns);
    free(pool);
}

eb_rpc_conn *eb_rpc_pool_get(eb_rpc_conn_pool *pool, int timeout_ms) {
    if (!pool || pool->closed) return NULL;

    pthread_mutex_lock(&pool->mutex);

    /* Try to find existing connected connection */
    for (int i = 0; i < pool->count; i++) {
        int idx = (pool->next_index + i) % pool->count;
        if (pool->conns[idx] && eb_rpc_conn_is_connected(pool->conns[idx])) {
            pool->next_index = (idx + 1) % pool->capacity;
            eb_rpc_conn *conn = pool->conns[idx];
            pool->conns[idx] = NULL;
            pool->count--;
            pthread_mutex_unlock(&pool->mutex);
            return conn;
        }
    }

    pthread_mutex_unlock(&pool->mutex);

    /* Create new connection */
    eb_rpc_conn *conn = eb_rpc_conn_create();
    if (!conn) return NULL;

    int rc = eb_rpc_conn_connect(conn, pool->host, pool->port, timeout_ms);
    if (rc != EB_OK) {
        eb_rpc_conn_destroy(conn);
        return NULL;
    }

    return conn;
}

void eb_rpc_pool_put(eb_rpc_conn_pool *pool, eb_rpc_conn *conn) {
    if (!pool || !conn) return;

    pthread_mutex_lock(&pool->mutex);

    if (pool->closed || !eb_rpc_conn_is_connected(conn) ||
        pool->count >= pool->capacity) {
        pthread_mutex_unlock(&pool->mutex);
        eb_rpc_conn_destroy(conn);
        return;
    }

    /* Find empty slot */
    for (int i = 0; i < pool->capacity; i++) {
        if (!pool->conns[i]) {
            pool->conns[i] = conn;
            pool->count++;
            pthread_mutex_unlock(&pool->mutex);
            return;
        }
    }

    pthread_mutex_unlock(&pool->mutex);
    eb_rpc_conn_destroy(conn);
}

/* ============================================================================
 * Server API
 * ============================================================================ */

eb_rpc_server *eb_rpc_server_create(eb_rpc_server_config *config) {
    if (!config) return NULL;

    eb_rpc_server *server = calloc(1, sizeof(eb_rpc_server));
    if (!server) return NULL;

    server->config = *config;
    server->listen_sock = -1;

    /* Set defaults */
    if (server->config.port == 0) {
        server->config.port = EB_RPC_DEFAULT_PORT;
    }
    if (server->config.backlog == 0) {
        server->config.backlog = EB_RPC_DEFAULT_BACKLOG;
    }
    if (server->config.max_connections == 0) {
        server->config.max_connections = 1000;
    }

    server->conn_capacity = server->config.max_connections;
    server->conns = calloc(server->conn_capacity, sizeof(eb_rpc_conn *));
    if (!server->conns) {
        free(server);
        return NULL;
    }

    server->handlers = calloc(64, sizeof(eb_rpc_handler_entry));
    if (!server->handlers) {
        free(server->conns);
        free(server);
        return NULL;
    }

    pthread_mutex_init(&server->mutex, NULL);
    return server;
}

void eb_rpc_server_destroy(eb_rpc_server *server) {
    if (!server) return;

    eb_rpc_server_stop(server);

    pthread_mutex_lock(&server->mutex);
    for (int i = 0; i < server->conn_count; i++) {
        eb_rpc_conn_destroy(server->conns[i]);
    }
    pthread_mutex_unlock(&server->mutex);

    pthread_mutex_destroy(&server->mutex);
    free(server->conns);
    free(server->handlers);
    free(server->worker_threads);
    free(server);
}

/* Accept thread */
static void *server_accept_thread(void *arg) {
    eb_rpc_server *server = (eb_rpc_server *)arg;

    while (server->running) {
        struct pollfd pfd = {.fd = server->listen_sock, .events = POLLIN};
        int rc = poll(&pfd, 1, 100);

        if (rc <= 0) continue;

        struct sockaddr_in addr;
        socklen_t addr_len = sizeof(addr);
        int client_sock = accept(server->listen_sock, (struct sockaddr *)&addr,
                                 &addr_len);
        if (client_sock < 0) continue;

        set_nonblocking(client_sock);
        set_nodelay(client_sock);
        set_keepalive(client_sock);

        /* Create connection */
        eb_rpc_conn *conn = eb_rpc_conn_create();
        if (!conn) {
            close(client_sock);
            continue;
        }

        conn->sock = client_sock;
        conn->state = RPC_CONN_CONNECTED;
        inet_ntop(AF_INET, &addr.sin_addr, conn->remote_addr,
                  sizeof(conn->remote_addr));
        conn->remote_port = ntohs(addr.sin_port);

        /* Add to server */
        pthread_mutex_lock(&server->mutex);
        if (server->conn_count < server->conn_capacity) {
            server->conns[server->conn_count++] = conn;
            server->total_connections++;
            server->active_connections++;
        } else {
            eb_rpc_conn_destroy(conn);
        }
        pthread_mutex_unlock(&server->mutex);
    }

    return NULL;
}

/* Worker thread - handles messages for connections */
static void *server_worker_thread(void *arg) {
    eb_rpc_server *server = (eb_rpc_server *)arg;
    eb_rpc_msg *request = eb_rpc_msg_create(RPC_MSG_PING, true);
    eb_rpc_msg *response = eb_rpc_msg_create(RPC_MSG_PONG, false);

    while (server->running) {
        /* Process connections */
        pthread_mutex_lock(&server->mutex);

        for (int i = 0; i < server->conn_count; i++) {
            eb_rpc_conn *conn = server->conns[i];
            if (!conn || !eb_rpc_conn_is_connected(conn)) continue;

            /* Try to receive message (non-blocking) */
            pthread_mutex_unlock(&server->mutex);

            eb_rpc_msg_reset(request);
            int rc = eb_rpc_conn_recv(conn, request, 10);

            if (rc == EB_OK) {
                /* Find handler */
                eb_rpc_handler handler = NULL;
                for (int j = 0; j < server->handler_count; j++) {
                    if (server->handlers[j].type == request->header.type) {
                        handler = server->handlers[j].handler;
                        break;
                    }
                }

                if (handler) {
                    eb_rpc_msg_reset(response);
                    response->header.type = request->header.type + 1;
                    response->header.request_id = request->header.request_id;

                    rc = handler(server->handler_ctx, conn, request, response);

                    /* Send response */
                    eb_rpc_conn_send(conn, response);
                    server->total_requests++;
                }
            } else if (rc == EB_ERR_CLOSED) {
                eb_rpc_conn_close(conn);
                server->active_connections--;
            }

            pthread_mutex_lock(&server->mutex);
        }

        pthread_mutex_unlock(&server->mutex);

        /* Brief sleep to avoid busy loop */
        usleep(1000);
    }

    eb_rpc_msg_destroy(request);
    eb_rpc_msg_destroy(response);
    return NULL;
}

int eb_rpc_server_start(eb_rpc_server *server) {
    if (!server) return EB_ERR_INVALID;

    /* Create listen socket */
    server->listen_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listen_sock < 0) return EB_ERR_IO;

    int opt = 1;
    setsockopt(server->listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(server->config.port);

    if (server->config.bind_addr[0]) {
        inet_pton(AF_INET, server->config.bind_addr, &addr.sin_addr);
    } else {
        addr.sin_addr.s_addr = INADDR_ANY;
    }

    if (bind(server->listen_sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(server->listen_sock);
        server->listen_sock = -1;
        return EB_ERR_IO;
    }

    if (listen(server->listen_sock, server->config.backlog) < 0) {
        close(server->listen_sock);
        server->listen_sock = -1;
        return EB_ERR_IO;
    }

    server->running = true;

    /* Start accept thread */
    pthread_create(&server->accept_thread, NULL, server_accept_thread, server);

    /* Start worker threads */
    server->worker_count = 4;
    server->worker_threads = calloc(server->worker_count, sizeof(pthread_t));
    for (int i = 0; i < server->worker_count; i++) {
        pthread_create(&server->worker_threads[i], NULL,
                       server_worker_thread, server);
    }

    return EB_OK;
}

int eb_rpc_server_stop(eb_rpc_server *server) {
    if (!server) return EB_ERR_INVALID;

    server->running = false;

    /* Close listen socket */
    if (server->listen_sock >= 0) {
        close(server->listen_sock);
        server->listen_sock = -1;
    }

    /* Join threads */
    pthread_join(server->accept_thread, NULL);
    for (int i = 0; i < server->worker_count; i++) {
        pthread_join(server->worker_threads[i], NULL);
    }

    return EB_OK;
}

int eb_rpc_server_register(eb_rpc_server *server, eb_rpc_msg_type type,
                           eb_rpc_handler handler) {
    if (!server || !handler) return EB_ERR_INVALID;

    pthread_mutex_lock(&server->mutex);

    if (server->handler_count >= 64) {
        pthread_mutex_unlock(&server->mutex);
        return EB_ERR_FULL;
    }

    server->handlers[server->handler_count].type = type;
    server->handlers[server->handler_count].handler = handler;
    server->handler_count++;

    pthread_mutex_unlock(&server->mutex);
    return EB_OK;
}

void eb_rpc_server_set_context(eb_rpc_server *server, void *ctx) {
    if (server) server->handler_ctx = ctx;
}

/* ============================================================================
 * Client API
 * ============================================================================ */

eb_rpc_client *eb_rpc_client_create(eb_rpc_client_config *config) {
    eb_rpc_client *client = calloc(1, sizeof(eb_rpc_client));
    if (!client) return NULL;

    if (config) {
        client->config = *config;
    } else {
        client->config.connect_timeout_ms = EB_RPC_DEFAULT_TIMEOUT;
        client->config.request_timeout_ms = EB_RPC_DEFAULT_TIMEOUT;
        client->config.pool_size = EB_RPC_DEFAULT_POOL_SIZE;
        client->config.max_retries = EB_RPC_MAX_RETRIES;
        client->config.retry_base_ms = EB_RPC_RETRY_BASE_MS;
    }

    client->pool_capacity = 16;
    client->pools = calloc(client->pool_capacity, sizeof(eb_rpc_conn_pool *));
    if (!client->pools) {
        free(client);
        return NULL;
    }

    pthread_mutex_init(&client->mutex, NULL);
    return client;
}

void eb_rpc_client_destroy(eb_rpc_client *client) {
    if (!client) return;

    client->closed = true;

    pthread_mutex_lock(&client->mutex);
    for (int i = 0; i < client->pool_count; i++) {
        eb_rpc_pool_destroy(client->pools[i]);
    }
    pthread_mutex_unlock(&client->mutex);

    pthread_mutex_destroy(&client->mutex);
    free(client->pools);
    free(client);
}

/* Get or create pool for host:port */
static eb_rpc_conn_pool *client_get_pool(eb_rpc_client *client,
                                         const char *host, uint16_t port) {
    pthread_mutex_lock(&client->mutex);

    /* Find existing pool */
    for (int i = 0; i < client->pool_count; i++) {
        if (strcmp(client->pools[i]->host, host) == 0 &&
            client->pools[i]->port == port) {
            eb_rpc_conn_pool *pool = client->pools[i];
            pthread_mutex_unlock(&client->mutex);
            return pool;
        }
    }

    /* Create new pool */
    if (client->pool_count >= client->pool_capacity) {
        size_t new_cap = client->pool_capacity * 2;
        eb_rpc_conn_pool **new_pools = realloc(client->pools,
                                               new_cap * sizeof(eb_rpc_conn_pool *));
        if (!new_pools) {
            pthread_mutex_unlock(&client->mutex);
            return NULL;
        }
        client->pools = new_pools;
        client->pool_capacity = new_cap;
    }

    eb_rpc_conn_pool *pool = eb_rpc_pool_create(host, port,
                                                client->config.pool_size);
    if (!pool) {
        pthread_mutex_unlock(&client->mutex);
        return NULL;
    }

    client->pools[client->pool_count++] = pool;
    pthread_mutex_unlock(&client->mutex);
    return pool;
}

int eb_rpc_client_call(eb_rpc_client *client, const char *host, uint16_t port,
                       eb_rpc_msg *request, eb_rpc_msg *response) {
    if (!client || !host || !request || !response) return EB_ERR_INVALID;
    if (client->closed) return EB_ERR_CLOSED;

    eb_rpc_conn_pool *pool = client_get_pool(client, host, port);
    if (!pool) return EB_ERR_NOMEM;

    int rc = EB_ERR_IO;
    int retries = 0;

    while (retries <= client->config.max_retries) {
        eb_rpc_conn *conn = eb_rpc_pool_get(pool,
                                            client->config.connect_timeout_ms);
        if (!conn) {
            retries++;
            usleep(client->config.retry_base_ms * (1 << retries) * 1000);
            continue;
        }

        rc = eb_rpc_conn_call(conn, request, response,
                              client->config.request_timeout_ms);

        if (rc == EB_OK) {
            eb_rpc_pool_put(pool, conn);
            return EB_OK;
        }

        eb_rpc_conn_destroy(conn);
        retries++;

        if (retries <= client->config.max_retries) {
            usleep(client->config.retry_base_ms * (1 << retries) * 1000);
        }
    }

    return rc;
}

int eb_rpc_client_send(eb_rpc_client *client, const char *host, uint16_t port,
                       eb_rpc_msg *msg) {
    if (!client || !host || !msg) return EB_ERR_INVALID;
    if (client->closed) return EB_ERR_CLOSED;

    eb_rpc_conn_pool *pool = client_get_pool(client, host, port);
    if (!pool) return EB_ERR_NOMEM;

    eb_rpc_conn *conn = eb_rpc_pool_get(pool, client->config.connect_timeout_ms);
    if (!conn) return EB_ERR_IO;

    int rc = eb_rpc_conn_send(conn, msg);
    eb_rpc_pool_put(pool, conn);

    return rc;
}

int eb_rpc_client_close_host(eb_rpc_client *client, const char *host,
                             uint16_t port) {
    if (!client || !host) return EB_ERR_INVALID;

    pthread_mutex_lock(&client->mutex);

    for (int i = 0; i < client->pool_count; i++) {
        if (strcmp(client->pools[i]->host, host) == 0 &&
            client->pools[i]->port == port) {
            eb_rpc_pool_destroy(client->pools[i]);
            /* Move last pool to this slot */
            client->pools[i] = client->pools[--client->pool_count];
            pthread_mutex_unlock(&client->mutex);
            return EB_OK;
        }
    }

    pthread_mutex_unlock(&client->mutex);
    return EB_ERR_NOTFOUND;
}
