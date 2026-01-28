/*
 * EBLite - Enhanced Database Lite
 *
 * A fast, lightweight SQL database engine with:
 * - Hybrid storage (B+Tree indexes + LSM-Tree data)
 * - Two-Phase Locking (2PL) concurrency
 * - Full distributed support (Raft, sharding, replication)
 * - ACID compliance with ARIES recovery
 * - JSON and BLOB/media storage support
 *
 * Public API Header
 */

#ifndef EBLITE_H
#define EBLITE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Version information */
#define EBLITE_VERSION_MAJOR 0
#define EBLITE_VERSION_MINOR 1
#define EBLITE_VERSION_PATCH 0

/* Configuration constants */
#define EBLITE_PAGE_SIZE        16384   /* 16KB pages */
#define EBLITE_MAX_KEY_SIZE     1024    /* Maximum key size */
#define EBLITE_MAX_VALUE_SIZE   (1024 * 1024 * 16)  /* 16MB max value */
#define EBLITE_MAX_TABLE_NAME   128     /* Maximum table name length */
#define EBLITE_MAX_COLUMN_NAME  64      /* Maximum column name length */
#define EBLITE_MAX_COLUMNS      256     /* Maximum columns per table */

/* Forward declarations */
typedef struct eblite_db eblite_db;
typedef struct eblite_stmt eblite_stmt;
typedef struct eblite_txn eblite_txn;
typedef struct eblite_result eblite_result;
typedef struct eblite_row eblite_row;
typedef struct eblite_cluster eblite_cluster;

/* ============================================================================
 * Error Codes
 * ============================================================================ */

typedef enum eblite_status {
    EBLITE_OK = 0,              /* Success */
    EBLITE_ERROR,               /* Generic error */
    EBLITE_NOMEM,               /* Out of memory */
    EBLITE_IOERR,               /* I/O error */
    EBLITE_CORRUPT,             /* Database corruption detected */
    EBLITE_NOTFOUND,            /* Record not found */
    EBLITE_EXISTS,              /* Record already exists */
    EBLITE_CONSTRAINT,          /* Constraint violation */
    EBLITE_MISMATCH,            /* Type mismatch */
    EBLITE_BUSY,                /* Database is busy */
    EBLITE_LOCKED,              /* Database is locked */
    EBLITE_READONLY,            /* Database is read-only */
    EBLITE_INTERRUPT,           /* Operation interrupted */
    EBLITE_FULL,                /* Database is full */
    EBLITE_CANTOPEN,            /* Cannot open database */
    EBLITE_PROTOCOL,            /* Protocol error */
    EBLITE_SCHEMA,              /* Schema error */
    EBLITE_TOOBIG,              /* Data too big */
    EBLITE_RANGE,               /* Value out of range */
    EBLITE_SYNTAX,              /* SQL syntax error */
    EBLITE_ABORT,               /* Transaction aborted */
    EBLITE_DEADLOCK,            /* Deadlock detected */
    EBLITE_TIMEOUT,             /* Operation timed out */
    EBLITE_AUTH,                /* Authorization error */
    EBLITE_NETWORK,             /* Network error */
    EBLITE_CLUSTER,             /* Cluster error */
    EBLITE_NOTLEADER,           /* Not the cluster leader */
} eblite_status;

/* ============================================================================
 * Data Types
 * ============================================================================ */

typedef enum eblite_type {
    EBLITE_TYPE_NULL = 0,
    EBLITE_TYPE_INTEGER,        /* 64-bit signed integer */
    EBLITE_TYPE_REAL,           /* 64-bit IEEE floating point */
    EBLITE_TYPE_TEXT,           /* UTF-8 text */
    EBLITE_TYPE_BLOB,           /* Binary data */
    EBLITE_TYPE_JSON,           /* JSON document */
    EBLITE_TYPE_DATETIME,       /* Timestamp with timezone */
    EBLITE_TYPE_BOOLEAN,        /* Boolean value */
} eblite_type;

/* Value union for efficient storage */
typedef struct eblite_value {
    eblite_type type;
    union {
        int64_t i;              /* Integer value */
        double r;               /* Real value */
        struct {
            const char *data;
            size_t len;
        } text;                 /* Text value */
        struct {
            const void *data;
            size_t len;
        } blob;                 /* Blob value */
        int64_t datetime;       /* Unix timestamp (microseconds) */
        bool b;                 /* Boolean value */
    } v;
} eblite_value;

/* ============================================================================
 * Isolation Levels
 * ============================================================================ */

typedef enum eblite_isolation {
    EBLITE_ISO_READ_UNCOMMITTED = 0,
    EBLITE_ISO_READ_COMMITTED,
    EBLITE_ISO_REPEATABLE_READ,
    EBLITE_ISO_SERIALIZABLE,
} eblite_isolation;

/* ============================================================================
 * Database Configuration
 * ============================================================================ */

typedef struct eblite_config {
    /* Storage settings */
    size_t page_size;           /* Page size (default: 16KB) */
    size_t buffer_pool_size;    /* Buffer pool size in bytes */
    size_t wal_size;            /* WAL size limit */
    const char *data_dir;       /* Data directory path */

    /* LSM settings */
    size_t memtable_size;       /* MemTable size before flush */
    int lsm_levels;             /* Number of LSM levels */
    double lsm_size_ratio;      /* Size ratio between levels */

    /* Transaction settings */
    eblite_isolation default_isolation;
    int lock_timeout_ms;        /* Lock wait timeout */
    int txn_timeout_ms;         /* Transaction timeout */

    /* Logging settings */
    bool sync_writes;           /* fsync after each write */
    int checkpoint_interval_ms; /* Checkpoint interval */

    /* Distributed settings */
    bool distributed;           /* Enable distributed mode */
    const char *cluster_id;     /* Cluster identifier */
    const char *node_id;        /* This node's identifier */
    const char **peer_addrs;    /* Array of peer addresses */
    int peer_count;             /* Number of peers */
    int election_timeout_ms;    /* Raft election timeout */
    int heartbeat_interval_ms;  /* Raft heartbeat interval */

    /* Resource limits */
    int max_connections;        /* Maximum concurrent connections */
    size_t max_memory;          /* Maximum memory usage */
    int query_timeout_ms;       /* Query timeout */
} eblite_config;

/* Default configuration */
extern const eblite_config EBLITE_DEFAULT_CONFIG;

/* ============================================================================
 * Database Lifecycle
 * ============================================================================ */

/* Open database with configuration */
eblite_status eblite_open(const char *path, const eblite_config *config, eblite_db **db);

/* Open database with defaults */
eblite_status eblite_open_default(const char *path, eblite_db **db);

/* Close database */
eblite_status eblite_close(eblite_db *db);

/* Get last error message */
const char *eblite_errmsg(eblite_db *db);

/* Get error code */
eblite_status eblite_errcode(eblite_db *db);

/* ============================================================================
 * SQL Execution
 * ============================================================================ */

/* Execute SQL statement directly */
eblite_status eblite_exec(eblite_db *db, const char *sql, eblite_result **result);

/* Execute SQL with callback */
typedef int (*eblite_callback)(void *ctx, int ncols, char **values, char **names);
eblite_status eblite_exec_callback(eblite_db *db, const char *sql,
                                    eblite_callback cb, void *ctx);

/* ============================================================================
 * Prepared Statements
 * ============================================================================ */

/* Prepare SQL statement */
eblite_status eblite_prepare(eblite_db *db, const char *sql, eblite_stmt **stmt);

/* Bind values to prepared statement */
eblite_status eblite_bind_null(eblite_stmt *stmt, int idx);
eblite_status eblite_bind_int(eblite_stmt *stmt, int idx, int64_t value);
eblite_status eblite_bind_real(eblite_stmt *stmt, int idx, double value);
eblite_status eblite_bind_text(eblite_stmt *stmt, int idx, const char *value, size_t len);
eblite_status eblite_bind_blob(eblite_stmt *stmt, int idx, const void *value, size_t len);
eblite_status eblite_bind_json(eblite_stmt *stmt, int idx, const char *value, size_t len);
eblite_status eblite_bind_datetime(eblite_stmt *stmt, int idx, int64_t timestamp);
eblite_status eblite_bind_bool(eblite_stmt *stmt, int idx, bool value);
eblite_status eblite_bind_value(eblite_stmt *stmt, int idx, const eblite_value *value);

/* Execute prepared statement */
eblite_status eblite_step(eblite_stmt *stmt);

/* Reset statement for re-execution */
eblite_status eblite_reset(eblite_stmt *stmt);

/* Clear all bindings */
eblite_status eblite_clear_bindings(eblite_stmt *stmt);

/* Finalize statement */
eblite_status eblite_finalize(eblite_stmt *stmt);

/* ============================================================================
 * Result Set Handling
 * ============================================================================ */

/* Get column count */
int eblite_column_count(eblite_stmt *stmt);

/* Get column name */
const char *eblite_column_name(eblite_stmt *stmt, int idx);

/* Get column type */
eblite_type eblite_column_type(eblite_stmt *stmt, int idx);

/* Get column values */
int64_t eblite_column_int(eblite_stmt *stmt, int idx);
double eblite_column_real(eblite_stmt *stmt, int idx);
const char *eblite_column_text(eblite_stmt *stmt, int idx);
size_t eblite_column_text_len(eblite_stmt *stmt, int idx);
const void *eblite_column_blob(eblite_stmt *stmt, int idx);
size_t eblite_column_blob_len(eblite_stmt *stmt, int idx);
const char *eblite_column_json(eblite_stmt *stmt, int idx);
int64_t eblite_column_datetime(eblite_stmt *stmt, int idx);
bool eblite_column_bool(eblite_stmt *stmt, int idx);
bool eblite_column_is_null(eblite_stmt *stmt, int idx);
eblite_status eblite_column_value(eblite_stmt *stmt, int idx, eblite_value *value);

/* Free result set */
eblite_status eblite_result_free(eblite_result *result);

/* ============================================================================
 * Transaction Control
 * ============================================================================ */

/* Begin transaction */
eblite_status eblite_txn_begin(eblite_db *db, eblite_isolation level, eblite_txn **txn);

/* Commit transaction */
eblite_status eblite_txn_commit(eblite_txn *txn);

/* Rollback transaction */
eblite_status eblite_txn_rollback(eblite_txn *txn);

/* Create savepoint */
eblite_status eblite_txn_savepoint(eblite_txn *txn, const char *name);

/* Release savepoint */
eblite_status eblite_txn_release(eblite_txn *txn, const char *name);

/* Rollback to savepoint */
eblite_status eblite_txn_rollback_to(eblite_txn *txn, const char *name);

/* Execute in transaction context */
eblite_status eblite_txn_exec(eblite_txn *txn, const char *sql, eblite_result **result);

/* ============================================================================
 * BLOB/Media Storage
 * ============================================================================ */

/* BLOB handle for streaming */
typedef struct eblite_blob eblite_blob;

/* Open BLOB for reading/writing */
eblite_status eblite_blob_open(eblite_db *db, const char *table, const char *column,
                                int64_t rowid, bool writable, eblite_blob **blob);

/* Read from BLOB */
eblite_status eblite_blob_read(eblite_blob *blob, void *buf, size_t len, size_t offset);

/* Write to BLOB */
eblite_status eblite_blob_write(eblite_blob *blob, const void *buf, size_t len, size_t offset);

/* Get BLOB size */
size_t eblite_blob_size(eblite_blob *blob);

/* Close BLOB handle */
eblite_status eblite_blob_close(eblite_blob *blob);

/* ============================================================================
 * JSON Operations
 * ============================================================================ */

/* Extract value from JSON by path */
eblite_status eblite_json_extract(const char *json, const char *path, eblite_value *result);

/* Check if JSON contains key */
bool eblite_json_contains(const char *json, const char *key);

/* Validate JSON string */
bool eblite_json_valid(const char *json);

/* ============================================================================
 * Schema Information
 * ============================================================================ */

/* Table information */
typedef struct eblite_table_info {
    char name[EBLITE_MAX_TABLE_NAME];
    int column_count;
    struct {
        char name[EBLITE_MAX_COLUMN_NAME];
        eblite_type type;
        bool nullable;
        bool primary_key;
    } columns[EBLITE_MAX_COLUMNS];
} eblite_table_info;

/* Get list of tables */
eblite_status eblite_list_tables(eblite_db *db, char ***tables, int *count);

/* Get table information */
eblite_status eblite_table_info(eblite_db *db, const char *table, eblite_table_info *info);

/* Free table list */
void eblite_free_table_list(char **tables, int count);

/* ============================================================================
 * Distributed Operations
 * ============================================================================ */

/* Initialize cluster */
eblite_status eblite_cluster_init(eblite_db *db, eblite_cluster **cluster);

/* Join existing cluster */
eblite_status eblite_cluster_join(eblite_db *db, const char *leader_addr,
                                   eblite_cluster **cluster);

/* Leave cluster */
eblite_status eblite_cluster_leave(eblite_cluster *cluster);

/* Get cluster leader */
eblite_status eblite_cluster_leader(eblite_cluster *cluster, char *addr, size_t len);

/* Check if this node is leader */
bool eblite_cluster_is_leader(eblite_cluster *cluster);

/* Get cluster status */
typedef struct eblite_cluster_status {
    char node_id[64];
    char leader_id[64];
    int term;
    int commit_index;
    int node_count;
    struct {
        char id[64];
        char addr[128];
        bool healthy;
        int match_index;
    } nodes[16];
} eblite_cluster_status;

eblite_status eblite_cluster_status(eblite_cluster *cluster, eblite_cluster_status *status);

/* ============================================================================
 * Sharding
 * ============================================================================ */

/* Sharding strategy */
typedef enum eblite_shard_strategy {
    EBLITE_SHARD_HASH,          /* Hash-based sharding */
    EBLITE_SHARD_RANGE,         /* Range-based sharding */
} eblite_shard_strategy;

/* Configure sharding for table */
eblite_status eblite_shard_table(eblite_db *db, const char *table,
                                  const char *shard_key, eblite_shard_strategy strategy,
                                  int shard_count);

/* Get shard for key */
int eblite_shard_for_key(eblite_db *db, const char *table, const eblite_value *key);

/* ============================================================================
 * Utilities
 * ============================================================================ */

/* Get library version string */
const char *eblite_version(void);

/* Get library version numbers */
void eblite_version_number(int *major, int *minor, int *patch);

/* Memory functions */
void *eblite_malloc(size_t size);
void *eblite_realloc(void *ptr, size_t size);
void eblite_free(void *ptr);

/* Set custom memory allocator */
typedef struct eblite_mem_methods {
    void *(*malloc)(size_t);
    void *(*realloc)(void *, size_t);
    void (*free)(void *);
} eblite_mem_methods;

eblite_status eblite_config_mem(const eblite_mem_methods *methods);

/* Database statistics */
typedef struct eblite_stats {
    /* Storage stats */
    size_t db_size;
    size_t wal_size;
    int page_count;
    int free_page_count;

    /* Buffer pool stats */
    size_t buffer_pool_size;
    size_t buffer_pool_used;
    uint64_t buffer_hits;
    uint64_t buffer_misses;
    double buffer_hit_ratio;

    /* Transaction stats */
    uint64_t txn_committed;
    uint64_t txn_aborted;
    uint64_t deadlocks;

    /* Query stats */
    uint64_t queries_executed;
    uint64_t rows_read;
    uint64_t rows_written;

    /* LSM stats */
    int lsm_levels;
    size_t lsm_size[8];
    uint64_t compactions;

    /* Distributed stats (if enabled) */
    int raft_term;
    int raft_commit_index;
    uint64_t replication_lag_ms;
} eblite_stats;

eblite_status eblite_get_stats(eblite_db *db, eblite_stats *stats);

/* Checkpoint database */
eblite_status eblite_checkpoint(eblite_db *db);

/* Compact database */
eblite_status eblite_compact(eblite_db *db);

/* Backup database */
eblite_status eblite_backup(eblite_db *db, const char *dest_path);

/* Restore from backup */
eblite_status eblite_restore(const char *backup_path, const char *dest_path);

#ifdef __cplusplus
}
#endif

#endif /* EBLITE_H */
