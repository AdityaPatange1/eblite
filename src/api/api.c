/*
 * EBLite - C API Implementation
 *
 * High-level API for database operations.
 */

#include "../../include/eblite.h"
#include "../parser/parser.h"
#include "../planner/planner.h"
#include "../executor/executor.h"
#include "../catalog/catalog.h"
#include "../storage/buffer.h"
#include "../storage/lsm.h"
#include "../txn/txn.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ============================================================================
 * Internal Structures
 * ============================================================================ */

struct eblite_db {
    char *path;
    eblite_config config;

    /* Components */
    eb_catalog *catalog;
    eb_buffer_pool *buffer;
    eb_lsm *lsm;
    eb_wal *wal;
    eb_txn_mgr *txn_mgr;
    eb_planner *planner;

    /* State */
    bool open;
    int error;
    char error_msg[256];
};

struct eblite_stmt {
    eblite_db *db;
    char *sql;
    eb_ast_node *ast;
    eb_plan *plan;
    eb_executor *executor;

    /* Parameters */
    eb_value *params;
    int param_count;
    int param_capacity;

    /* Results */
    eb_batch *current_batch;
    int current_row;

    /* State */
    bool prepared;
    bool executed;
    int error;
    char error_msg[256];
};

struct eblite_result {
    eblite_stmt *stmt;
    eb_batch *batch;
    int row_count;
    int col_count;
};

/* ============================================================================
 * Error Handling
 * ============================================================================ */

static void set_db_error(eblite_db *db, int code, const char *fmt, ...) {
    db->error = code;
    va_list args;
    va_start(args, fmt);
    vsnprintf(db->error_msg, sizeof(db->error_msg), fmt, args);
    va_end(args);
}

static void set_stmt_error(eblite_stmt *stmt, int code, const char *fmt, ...) {
    stmt->error = code;
    va_list args;
    va_start(args, fmt);
    vsnprintf(stmt->error_msg, sizeof(stmt->error_msg), fmt, args);
    va_end(args);
}

/* ============================================================================
 * Configuration
 * ============================================================================ */

eblite_config eblite_default_config(void) {
    return (eblite_config){
        .page_size = 16384,
        .cache_size = 256 * 1024 * 1024,  /* 256MB */
        .wal_size = 64 * 1024 * 1024,     /* 64MB */
        .sync_mode = EBLITE_SYNC_NORMAL,
        .journal_mode = EBLITE_JOURNAL_WAL,
        .isolation = EBLITE_ISOLATION_READ_COMMITTED,
        .max_connections = 100,
        .timeout_ms = 30000,
    };
}

/* ============================================================================
 * Database Operations
 * ============================================================================ */

eblite_db *eblite_open(const char *path, eblite_config *config) {
    eblite_db *db = calloc(1, sizeof(eblite_db));
    if (!db) return NULL;

    db->path = strdup(path);
    if (config) {
        db->config = *config;
    } else {
        db->config = eblite_default_config();
    }

    /* Create data directory if needed */
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "mkdir -p %s", path);
    system(cmd);

    /* Initialize catalog */
    db->catalog = eb_catalog_create(path);
    if (!db->catalog) {
        set_db_error(db, EBLITE_ERROR, "Failed to create catalog");
        goto error;
    }

    /* Load existing catalog */
    eb_catalog_load(db->catalog);

    /* Initialize buffer pool */
    int num_frames = db->config.cache_size / db->config.page_size;
    char db_path[512];
    snprintf(db_path, sizeof(db_path), "%s/data.db", path);
    db->buffer = eb_buffer_pool_create(num_frames, db_path);
    if (!db->buffer) {
        set_db_error(db, EBLITE_ERROR, "Failed to create buffer pool");
        goto error;
    }

    /* Initialize WAL */
    char wal_path[512];
    snprintf(wal_path, sizeof(wal_path), "%s/wal", path);
    db->wal = eb_wal_create(wal_path, db->config.wal_size);
    if (!db->wal) {
        set_db_error(db, EBLITE_ERROR, "Failed to create WAL");
        goto error;
    }

    /* Initialize LSM storage */
    char lsm_path[512];
    snprintf(lsm_path, sizeof(lsm_path), "%s/lsm", path);
    db->lsm = eb_lsm_create(lsm_path);
    if (!db->lsm) {
        set_db_error(db, EBLITE_ERROR, "Failed to create LSM");
        goto error;
    }

    /* Initialize transaction manager */
    db->txn_mgr = eb_txn_mgr_create(db->wal, db->config.max_connections);
    if (!db->txn_mgr) {
        set_db_error(db, EBLITE_ERROR, "Failed to create transaction manager");
        goto error;
    }

    /* Initialize planner */
    db->planner = eb_planner_create(db->catalog);
    if (!db->planner) {
        set_db_error(db, EBLITE_ERROR, "Failed to create planner");
        goto error;
    }

    db->open = true;
    return db;

error:
    eblite_close(db);
    return NULL;
}

void eblite_close(eblite_db *db) {
    if (!db) return;

    /* Save catalog */
    if (db->catalog) {
        eb_catalog_save(db->catalog);
        eb_catalog_destroy(db->catalog);
    }

    /* Cleanup components */
    if (db->planner) eb_planner_destroy(db->planner);
    if (db->txn_mgr) eb_txn_mgr_destroy(db->txn_mgr);
    if (db->lsm) eb_lsm_destroy(db->lsm);
    if (db->wal) eb_wal_destroy(db->wal);
    if (db->buffer) eb_buffer_pool_destroy(db->buffer);

    free(db->path);
    free(db);
}

int eblite_error(eblite_db *db) {
    return db ? db->error : EBLITE_ERROR;
}

const char *eblite_errmsg(eblite_db *db) {
    return db ? db->error_msg : "Invalid database";
}

/* ============================================================================
 * Statement Operations
 * ============================================================================ */

eblite_stmt *eblite_prepare(eblite_db *db, const char *sql) {
    if (!db || !db->open || !sql) return NULL;

    eblite_stmt *stmt = calloc(1, sizeof(eblite_stmt));
    if (!stmt) return NULL;

    stmt->db = db;
    stmt->sql = strdup(sql);
    stmt->param_capacity = 8;
    stmt->params = calloc(stmt->param_capacity, sizeof(eb_value));

    /* Parse SQL */
    eb_parser parser;
    eb_parser_init(&parser, sql, strlen(sql));
    stmt->ast = eb_parser_parse(&parser);

    if (!stmt->ast) {
        set_stmt_error(stmt, EBLITE_ERROR, "Parse error: %s",
                       eb_parser_error_msg(&parser));
        return stmt;
    }

    /* Generate plan */
    stmt->plan = eb_planner_plan(db->planner, stmt->ast);
    if (!stmt->plan) {
        set_stmt_error(stmt, EBLITE_ERROR, "Planning failed");
        return stmt;
    }

    /* Create executor */
    stmt->executor = eb_executor_create(db->catalog, db->buffer, db->lsm);
    if (!stmt->executor) {
        set_stmt_error(stmt, EBLITE_ERROR, "Failed to create executor");
        return stmt;
    }

    if (eb_executor_prepare(stmt->executor, stmt->plan) != 0) {
        set_stmt_error(stmt, EBLITE_ERROR, "Failed to prepare executor");
        return stmt;
    }

    stmt->prepared = true;
    return stmt;
}

void eblite_finalize(eblite_stmt *stmt) {
    if (!stmt) return;

    if (stmt->executor) eb_executor_destroy(stmt->executor);
    if (stmt->plan) eb_plan_destroy(stmt->plan);
    if (stmt->ast) eb_ast_node_destroy(stmt->ast);
    if (stmt->current_batch) eb_batch_destroy(stmt->current_batch);

    for (int i = 0; i < stmt->param_count; i++) {
        eb_value_free(&stmt->params[i]);
    }
    free(stmt->params);
    free(stmt->sql);
    free(stmt);
}

int eblite_bind_null(eblite_stmt *stmt, int index) {
    if (!stmt || index < 1) return EBLITE_MISUSE;

    int idx = index - 1;
    if (idx >= stmt->param_capacity) {
        int new_cap = stmt->param_capacity * 2;
        while (new_cap <= idx) new_cap *= 2;
        stmt->params = realloc(stmt->params, new_cap * sizeof(eb_value));
        stmt->param_capacity = new_cap;
    }

    stmt->params[idx] = eb_value_null();
    if (idx >= stmt->param_count) stmt->param_count = idx + 1;

    return EBLITE_OK;
}

int eblite_bind_int(eblite_stmt *stmt, int index, int64_t value) {
    if (!stmt || index < 1) return EBLITE_MISUSE;

    int idx = index - 1;
    if (idx >= stmt->param_capacity) {
        int new_cap = stmt->param_capacity * 2;
        while (new_cap <= idx) new_cap *= 2;
        stmt->params = realloc(stmt->params, new_cap * sizeof(eb_value));
        stmt->param_capacity = new_cap;
    }

    stmt->params[idx] = eb_value_int(value);
    if (idx >= stmt->param_count) stmt->param_count = idx + 1;

    eb_executor_bind_param(stmt->executor, idx, &stmt->params[idx]);

    return EBLITE_OK;
}

int eblite_bind_double(eblite_stmt *stmt, int index, double value) {
    if (!stmt || index < 1) return EBLITE_MISUSE;

    int idx = index - 1;
    stmt->params[idx] = eb_value_float(value);
    if (idx >= stmt->param_count) stmt->param_count = idx + 1;

    eb_executor_bind_param(stmt->executor, idx, &stmt->params[idx]);

    return EBLITE_OK;
}

int eblite_bind_text(eblite_stmt *stmt, int index, const char *value, int len) {
    if (!stmt || index < 1) return EBLITE_MISUSE;

    int idx = index - 1;
    if (len < 0) len = strlen(value);

    stmt->params[idx] = eb_value_string(value, len);
    if (idx >= stmt->param_count) stmt->param_count = idx + 1;

    eb_executor_bind_param(stmt->executor, idx, &stmt->params[idx]);

    return EBLITE_OK;
}

int eblite_bind_blob(eblite_stmt *stmt, int index, const void *value, int len) {
    if (!stmt || index < 1) return EBLITE_MISUSE;

    int idx = index - 1;
    stmt->params[idx] = eb_value_blob(value, len);
    if (idx >= stmt->param_count) stmt->param_count = idx + 1;

    eb_executor_bind_param(stmt->executor, idx, &stmt->params[idx]);

    return EBLITE_OK;
}

int eblite_step(eblite_stmt *stmt) {
    if (!stmt || !stmt->prepared) return EBLITE_MISUSE;

    /* Get next row */
    if (!stmt->executed) {
        stmt->current_batch = eb_executor_fetch(stmt->executor);
        stmt->current_row = 0;
        stmt->executed = true;
    }

    if (!stmt->current_batch) return EBLITE_DONE;

    if (stmt->current_row >= stmt->current_batch->count) {
        eb_batch_destroy(stmt->current_batch);
        stmt->current_batch = eb_executor_fetch(stmt->executor);
        stmt->current_row = 0;

        if (!stmt->current_batch || stmt->current_batch->count == 0) {
            return EBLITE_DONE;
        }
    }

    stmt->current_row++;
    return EBLITE_ROW;
}

int eblite_reset(eblite_stmt *stmt) {
    if (!stmt) return EBLITE_MISUSE;

    if (stmt->current_batch) {
        eb_batch_destroy(stmt->current_batch);
        stmt->current_batch = NULL;
    }

    eb_executor_close(stmt->executor);
    stmt->current_row = 0;
    stmt->executed = false;

    return EBLITE_OK;
}

int eblite_column_count(eblite_stmt *stmt) {
    if (!stmt || !stmt->executor) return 0;
    return eb_executor_column_count(stmt->executor);
}

const char *eblite_column_name(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->executor) return NULL;
    return eb_executor_column_name(stmt->executor, index);
}

int eblite_column_type(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->executor) return EBLITE_TYPE_NULL;

    eb_data_type type = eb_executor_column_type(stmt->executor, index);
    switch (type) {
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
            return EBLITE_TYPE_INTEGER;
        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            return EBLITE_TYPE_FLOAT;
        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR:
            return EBLITE_TYPE_TEXT;
        case TYPE_BLOB:
            return EBLITE_TYPE_BLOB;
        default:
            return EBLITE_TYPE_NULL;
    }
}

int64_t eblite_column_int(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->current_batch) return 0;
    if (stmt->current_row <= 0) return 0;

    eb_tuple *tuple = eb_batch_get(stmt->current_batch, stmt->current_row - 1);
    if (!tuple) return 0;

    eb_value *val = eb_tuple_get(tuple, index);
    if (!val || val->is_null) return 0;

    if (val->type == TYPE_BIGINT || val->type == TYPE_INTEGER) {
        return val->v.i64;
    }
    if (val->type == TYPE_DOUBLE || val->type == TYPE_REAL) {
        return (int64_t)val->v.f64;
    }

    return 0;
}

double eblite_column_double(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->current_batch) return 0.0;
    if (stmt->current_row <= 0) return 0.0;

    eb_tuple *tuple = eb_batch_get(stmt->current_batch, stmt->current_row - 1);
    if (!tuple) return 0.0;

    eb_value *val = eb_tuple_get(tuple, index);
    if (!val || val->is_null) return 0.0;

    if (val->type == TYPE_DOUBLE || val->type == TYPE_REAL) {
        return val->v.f64;
    }
    if (val->type == TYPE_BIGINT || val->type == TYPE_INTEGER) {
        return (double)val->v.i64;
    }

    return 0.0;
}

const char *eblite_column_text(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->current_batch) return NULL;
    if (stmt->current_row <= 0) return NULL;

    eb_tuple *tuple = eb_batch_get(stmt->current_batch, stmt->current_row - 1);
    if (!tuple) return NULL;

    eb_value *val = eb_tuple_get(tuple, index);
    if (!val || val->is_null) return NULL;

    if (val->type == TYPE_TEXT || val->type == TYPE_VARCHAR) {
        return val->v.str.data;
    }

    return NULL;
}

const void *eblite_column_blob(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->current_batch) return NULL;
    if (stmt->current_row <= 0) return NULL;

    eb_tuple *tuple = eb_batch_get(stmt->current_batch, stmt->current_row - 1);
    if (!tuple) return NULL;

    eb_value *val = eb_tuple_get(tuple, index);
    if (!val || val->is_null || val->type != TYPE_BLOB) return NULL;

    return val->v.blob.data;
}

int eblite_column_bytes(eblite_stmt *stmt, int index) {
    if (!stmt || !stmt->current_batch) return 0;
    if (stmt->current_row <= 0) return 0;

    eb_tuple *tuple = eb_batch_get(stmt->current_batch, stmt->current_row - 1);
    if (!tuple) return 0;

    eb_value *val = eb_tuple_get(tuple, index);
    if (!val || val->is_null) return 0;

    if (val->type == TYPE_BLOB) {
        return val->v.blob.len;
    }
    if (val->type == TYPE_TEXT || val->type == TYPE_VARCHAR) {
        return val->v.str.len;
    }

    return 0;
}

/* ============================================================================
 * Convenience Functions
 * ============================================================================ */

int eblite_exec(eblite_db *db, const char *sql) {
    eblite_stmt *stmt = eblite_prepare(db, sql);
    if (!stmt) return EBLITE_ERROR;

    int rc;
    while ((rc = eblite_step(stmt)) == EBLITE_ROW) {
        /* Process rows */
    }

    eblite_finalize(stmt);

    return rc == EBLITE_DONE ? EBLITE_OK : rc;
}

/* ============================================================================
 * Transaction Functions
 * ============================================================================ */

int eblite_begin(eblite_db *db) {
    return eblite_exec(db, "BEGIN");
}

int eblite_commit(eblite_db *db) {
    return eblite_exec(db, "COMMIT");
}

int eblite_rollback(eblite_db *db) {
    return eblite_exec(db, "ROLLBACK");
}

/* ============================================================================
 * Utility Functions
 * ============================================================================ */

int64_t eblite_last_insert_rowid(eblite_db *db) {
    /* TODO: Implement */
    return 0;
}

int64_t eblite_changes(eblite_db *db) {
    /* TODO: Implement */
    return 0;
}

const char *eblite_version(void) {
    return EBLITE_VERSION;
}

int eblite_version_number(void) {
    return EBLITE_VERSION_NUMBER;
}
