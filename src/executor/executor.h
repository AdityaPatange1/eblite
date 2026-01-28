/*
 * EBLite - Query Executor
 *
 * Volcano-style iterator model for query execution.
 * Supports vectorized batch processing for performance.
 */

#ifndef EBLITE_EXECUTOR_H
#define EBLITE_EXECUTOR_H

#include "../planner/planner.h"
#include "../storage/buffer.h"
#include "../storage/btree.h"
#include "../storage/lsm.h"
#include "../catalog/catalog.h"
#include <stdint.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_executor eb_executor;
typedef struct eb_exec_node eb_exec_node;
typedef struct eb_tuple eb_tuple;
typedef struct eb_batch eb_batch;
typedef struct eb_exec_context eb_exec_context;

/* Execution batch size */
#define EB_BATCH_SIZE   1024

/* Value representation */
typedef struct eb_value {
    eb_data_type type;
    bool is_null;
    union {
        int64_t i64;
        double f64;
        bool boolean;
        struct {
            char *data;
            size_t len;
        } str;
        struct {
            uint8_t *data;
            size_t len;
        } blob;
    } v;
} eb_value;

/* Tuple (row) */
struct eb_tuple {
    eb_value *values;       /* Column values */
    int count;              /* Number of columns */
    uint32_t flags;         /* Tuple flags */
};

/* Batch of tuples for vectorized execution */
struct eb_batch {
    eb_tuple *tuples;       /* Array of tuples */
    int count;              /* Current count */
    int capacity;           /* Maximum capacity */
    bool end_of_data;       /* No more data */
};

/* Execution state for each node type */
typedef struct eb_scan_state {
    eb_table_def *table;
    eb_lsm_iter *lsm_iter;
    eb_btree_cursor *btree_cursor;
    uint64_t current_page;
    int current_slot;
    bool done;
} eb_scan_state;

typedef struct eb_join_state {
    eb_batch *outer_batch;
    int outer_pos;
    eb_batch *inner_batch;
    int inner_pos;
    void *hash_table;       /* For hash join */
    bool outer_done;
} eb_join_state;

typedef struct eb_sort_state {
    eb_batch *sorted;
    int current_pos;
    bool sorted_done;
    void *sort_state;       /* External sort state */
} eb_sort_state;

typedef struct eb_agg_state {
    eb_value *accumulators; /* One per aggregate */
    int64_t *counts;        /* For COUNT/AVG */
    eb_value *group_key;    /* Current group key */
    void *hash_table;       /* For hash aggregation */
    bool first_row;
} eb_agg_state;

/* Execution node (runtime state for plan node) */
struct eb_exec_node {
    eb_plan_node *plan;     /* Plan node */
    eb_exec_node *left;     /* Left child */
    eb_exec_node *right;    /* Right child */

    /* Iterator interface */
    void (*init)(eb_exec_node *node, eb_exec_context *ctx);
    eb_batch *(*next)(eb_exec_node *node, eb_exec_context *ctx);
    void (*close)(eb_exec_node *node, eb_exec_context *ctx);

    /* State */
    bool initialized;
    bool exhausted;

    /* Type-specific state */
    union {
        eb_scan_state scan;
        eb_join_state join;
        eb_sort_state sort;
        eb_agg_state agg;
        struct {
            int64_t returned;
            int64_t skipped;
        } limit;
        struct {
            eb_batch *values;
            int pos;
        } values;
    } state;
};

/* Execution context */
struct eb_exec_context {
    eb_catalog *catalog;
    eb_buffer_pool *buffer;
    eb_lsm *lsm;

    /* Parameters */
    eb_value *params;
    int param_count;

    /* Transaction info */
    uint64_t txn_id;
    uint64_t snapshot_lsn;

    /* Resource limits */
    size_t mem_limit;
    size_t mem_used;
    uint64_t row_limit;

    /* Statistics */
    uint64_t rows_scanned;
    uint64_t rows_returned;
    uint64_t pages_read;
    uint64_t pages_written;

    /* Error handling */
    int error_code;
    char error_msg[256];
};

/* Executor */
struct eb_executor {
    eb_exec_context ctx;
    eb_exec_node *root;
    eb_plan *plan;
    bool started;
    bool finished;
};

/* ============================================================================
 * Executor API
 * ============================================================================ */

/* Create/destroy executor */
eb_executor *eb_executor_create(eb_catalog *catalog, eb_buffer_pool *buffer,
                                 eb_lsm *lsm);
void eb_executor_destroy(eb_executor *exec);

/* Execute plan */
int eb_executor_prepare(eb_executor *exec, eb_plan *plan);
int eb_executor_bind_param(eb_executor *exec, int index, eb_value *value);
eb_batch *eb_executor_fetch(eb_executor *exec);
int eb_executor_execute(eb_executor *exec);  /* For DML */
void eb_executor_close(eb_executor *exec);

/* Query results */
int eb_executor_column_count(eb_executor *exec);
const char *eb_executor_column_name(eb_executor *exec, int index);
eb_data_type eb_executor_column_type(eb_executor *exec, int index);
uint64_t eb_executor_affected_rows(eb_executor *exec);

/* Error handling */
int eb_executor_error(eb_executor *exec);
const char *eb_executor_error_msg(eb_executor *exec);

/* ============================================================================
 * Value Operations
 * ============================================================================ */

/* Create values */
eb_value eb_value_null(void);
eb_value eb_value_int(int64_t val);
eb_value eb_value_float(double val);
eb_value eb_value_bool(bool val);
eb_value eb_value_string(const char *str, size_t len);
eb_value eb_value_blob(const uint8_t *data, size_t len);

/* Value operations */
void eb_value_free(eb_value *val);
eb_value eb_value_copy(eb_value *val);
int eb_value_compare(eb_value *a, eb_value *b);
bool eb_value_is_true(eb_value *val);
char *eb_value_to_string(eb_value *val);

/* Type conversion */
eb_value eb_value_cast(eb_value *val, eb_data_type target);

/* ============================================================================
 * Tuple Operations
 * ============================================================================ */

/* Create/destroy tuples */
eb_tuple *eb_tuple_create(int count);
void eb_tuple_destroy(eb_tuple *tuple);
eb_tuple *eb_tuple_copy(eb_tuple *tuple);

/* Tuple access */
eb_value *eb_tuple_get(eb_tuple *tuple, int index);
void eb_tuple_set(eb_tuple *tuple, int index, eb_value *value);

/* ============================================================================
 * Batch Operations
 * ============================================================================ */

/* Create/destroy batches */
eb_batch *eb_batch_create(int capacity);
void eb_batch_destroy(eb_batch *batch);
void eb_batch_reset(eb_batch *batch);

/* Batch manipulation */
int eb_batch_add(eb_batch *batch, eb_tuple *tuple);
eb_tuple *eb_batch_get(eb_batch *batch, int index);

/* ============================================================================
 * Expression Evaluation
 * ============================================================================ */

/* Evaluate expression on tuple */
eb_value eb_eval_expr(eb_plan_expr *expr, eb_tuple *tuple,
                      eb_exec_context *ctx);

/* Evaluate predicate */
bool eb_eval_predicate(eb_plan_expr *expr, eb_tuple *tuple,
                       eb_exec_context *ctx);

/* ============================================================================
 * Aggregate Functions
 * ============================================================================ */

typedef enum eb_agg_type {
    AGG_COUNT,
    AGG_SUM,
    AGG_AVG,
    AGG_MIN,
    AGG_MAX,
    AGG_COUNT_DISTINCT,
} eb_agg_type;

/* Initialize aggregate */
void eb_agg_init(eb_agg_type type, eb_value *acc);

/* Update aggregate with value */
void eb_agg_update(eb_agg_type type, eb_value *acc, eb_value *val,
                   int64_t *count);

/* Finalize aggregate */
eb_value eb_agg_finalize(eb_agg_type type, eb_value *acc, int64_t count);

#endif /* EBLITE_EXECUTOR_H */
