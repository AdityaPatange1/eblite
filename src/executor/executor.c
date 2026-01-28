/*
 * EBLite - Query Executor Implementation
 *
 * Volcano-style iterator execution with vectorized batching.
 */

#include "executor.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

/* ============================================================================
 * Value Operations
 * ============================================================================ */

eb_value eb_value_null(void) {
    return (eb_value){.is_null = true};
}

eb_value eb_value_int(int64_t val) {
    return (eb_value){.type = TYPE_BIGINT, .is_null = false, .v.i64 = val};
}

eb_value eb_value_float(double val) {
    return (eb_value){.type = TYPE_DOUBLE, .is_null = false, .v.f64 = val};
}

eb_value eb_value_bool(bool val) {
    return (eb_value){.type = TYPE_BOOLEAN, .is_null = false, .v.boolean = val};
}

eb_value eb_value_string(const char *str, size_t len) {
    eb_value val = {.type = TYPE_TEXT, .is_null = false};
    val.v.str.data = malloc(len + 1);
    if (val.v.str.data) {
        memcpy(val.v.str.data, str, len);
        val.v.str.data[len] = '\0';
        val.v.str.len = len;
    } else {
        val.is_null = true;
    }
    return val;
}

eb_value eb_value_blob(const uint8_t *data, size_t len) {
    eb_value val = {.type = TYPE_BLOB, .is_null = false};
    val.v.blob.data = malloc(len);
    if (val.v.blob.data) {
        memcpy(val.v.blob.data, data, len);
        val.v.blob.len = len;
    } else {
        val.is_null = true;
    }
    return val;
}

void eb_value_free(eb_value *val) {
    if (!val) return;
    if (val->type == TYPE_TEXT || val->type == TYPE_VARCHAR ||
        val->type == TYPE_CHAR) {
        free(val->v.str.data);
        val->v.str.data = NULL;
    } else if (val->type == TYPE_BLOB) {
        free(val->v.blob.data);
        val->v.blob.data = NULL;
    }
    val->is_null = true;
}

eb_value eb_value_copy(eb_value *val) {
    if (!val || val->is_null) return eb_value_null();

    eb_value copy = *val;
    if (val->type == TYPE_TEXT || val->type == TYPE_VARCHAR ||
        val->type == TYPE_CHAR) {
        copy.v.str.data = malloc(val->v.str.len + 1);
        if (copy.v.str.data) {
            memcpy(copy.v.str.data, val->v.str.data, val->v.str.len + 1);
        } else {
            copy.is_null = true;
        }
    } else if (val->type == TYPE_BLOB) {
        copy.v.blob.data = malloc(val->v.blob.len);
        if (copy.v.blob.data) {
            memcpy(copy.v.blob.data, val->v.blob.data, val->v.blob.len);
        } else {
            copy.is_null = true;
        }
    }
    return copy;
}

int eb_value_compare(eb_value *a, eb_value *b) {
    if (a->is_null && b->is_null) return 0;
    if (a->is_null) return -1;
    if (b->is_null) return 1;

    switch (a->type) {
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
            if (a->v.i64 < b->v.i64) return -1;
            if (a->v.i64 > b->v.i64) return 1;
            return 0;

        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            if (a->v.f64 < b->v.f64) return -1;
            if (a->v.f64 > b->v.f64) return 1;
            return 0;

        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR: {
            size_t min_len = a->v.str.len < b->v.str.len ? a->v.str.len : b->v.str.len;
            int cmp = memcmp(a->v.str.data, b->v.str.data, min_len);
            if (cmp != 0) return cmp;
            if (a->v.str.len < b->v.str.len) return -1;
            if (a->v.str.len > b->v.str.len) return 1;
            return 0;
        }

        case TYPE_BOOLEAN:
            return (int)a->v.boolean - (int)b->v.boolean;

        default:
            return 0;
    }
}

bool eb_value_is_true(eb_value *val) {
    if (val->is_null) return false;

    switch (val->type) {
        case TYPE_BOOLEAN:
            return val->v.boolean;
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
            return val->v.i64 != 0;
        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            return val->v.f64 != 0.0;
        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR:
            return val->v.str.len > 0;
        default:
            return false;
    }
}

char *eb_value_to_string(eb_value *val) {
    char *buf = malloc(64);
    if (!buf) return NULL;

    if (val->is_null) {
        strcpy(buf, "NULL");
        return buf;
    }

    switch (val->type) {
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
            snprintf(buf, 64, "%ld", val->v.i64);
            break;
        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            snprintf(buf, 64, "%g", val->v.f64);
            break;
        case TYPE_BOOLEAN:
            strcpy(buf, val->v.boolean ? "true" : "false");
            break;
        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR:
            free(buf);
            buf = malloc(val->v.str.len + 1);
            if (buf) {
                memcpy(buf, val->v.str.data, val->v.str.len);
                buf[val->v.str.len] = '\0';
            }
            break;
        default:
            strcpy(buf, "?");
            break;
    }

    return buf;
}

eb_value eb_value_cast(eb_value *val, eb_data_type target) {
    if (val->is_null) return eb_value_null();
    if (val->type == target) return eb_value_copy(val);

    switch (target) {
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
            if (eb_type_is_numeric(val->type)) {
                if (val->type == TYPE_REAL || val->type == TYPE_DOUBLE) {
                    return eb_value_int((int64_t)val->v.f64);
                }
                return eb_value_int(val->v.i64);
            }
            if (eb_type_is_string(val->type)) {
                return eb_value_int(atol(val->v.str.data));
            }
            break;

        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            if (eb_type_is_numeric(val->type)) {
                if (val->type == TYPE_REAL || val->type == TYPE_DOUBLE) {
                    return eb_value_float(val->v.f64);
                }
                return eb_value_float((double)val->v.i64);
            }
            if (eb_type_is_string(val->type)) {
                return eb_value_float(atof(val->v.str.data));
            }
            break;

        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR: {
            char *str = eb_value_to_string(val);
            eb_value result = eb_value_string(str, strlen(str));
            free(str);
            return result;
        }

        case TYPE_BOOLEAN:
            return eb_value_bool(eb_value_is_true(val));

        default:
            break;
    }

    return eb_value_null();
}

/* ============================================================================
 * Tuple Operations
 * ============================================================================ */

eb_tuple *eb_tuple_create(int count) {
    eb_tuple *tuple = calloc(1, sizeof(eb_tuple));
    if (!tuple) return NULL;

    tuple->count = count;
    tuple->values = calloc(count, sizeof(eb_value));
    if (!tuple->values) {
        free(tuple);
        return NULL;
    }

    for (int i = 0; i < count; i++) {
        tuple->values[i] = eb_value_null();
    }

    return tuple;
}

void eb_tuple_destroy(eb_tuple *tuple) {
    if (!tuple) return;

    for (int i = 0; i < tuple->count; i++) {
        eb_value_free(&tuple->values[i]);
    }
    free(tuple->values);
    free(tuple);
}

eb_tuple *eb_tuple_copy(eb_tuple *tuple) {
    if (!tuple) return NULL;

    eb_tuple *copy = eb_tuple_create(tuple->count);
    if (!copy) return NULL;

    for (int i = 0; i < tuple->count; i++) {
        copy->values[i] = eb_value_copy(&tuple->values[i]);
    }
    copy->flags = tuple->flags;

    return copy;
}

eb_value *eb_tuple_get(eb_tuple *tuple, int index) {
    if (!tuple || index < 0 || index >= tuple->count) return NULL;
    return &tuple->values[index];
}

void eb_tuple_set(eb_tuple *tuple, int index, eb_value *value) {
    if (!tuple || index < 0 || index >= tuple->count) return;
    eb_value_free(&tuple->values[index]);
    tuple->values[index] = eb_value_copy(value);
}

/* ============================================================================
 * Batch Operations
 * ============================================================================ */

eb_batch *eb_batch_create(int capacity) {
    eb_batch *batch = calloc(1, sizeof(eb_batch));
    if (!batch) return NULL;

    batch->capacity = capacity;
    batch->tuples = calloc(capacity, sizeof(eb_tuple));
    if (!batch->tuples) {
        free(batch);
        return NULL;
    }

    return batch;
}

void eb_batch_destroy(eb_batch *batch) {
    if (!batch) return;

    for (int i = 0; i < batch->count; i++) {
        for (int j = 0; j < batch->tuples[i].count; j++) {
            eb_value_free(&batch->tuples[i].values[j]);
        }
        free(batch->tuples[i].values);
    }
    free(batch->tuples);
    free(batch);
}

void eb_batch_reset(eb_batch *batch) {
    if (!batch) return;

    for (int i = 0; i < batch->count; i++) {
        for (int j = 0; j < batch->tuples[i].count; j++) {
            eb_value_free(&batch->tuples[i].values[j]);
        }
        free(batch->tuples[i].values);
        batch->tuples[i].values = NULL;
        batch->tuples[i].count = 0;
    }
    batch->count = 0;
    batch->end_of_data = false;
}

int eb_batch_add(eb_batch *batch, eb_tuple *tuple) {
    if (!batch || batch->count >= batch->capacity) return -1;

    /* Copy tuple into batch */
    eb_tuple *dest = &batch->tuples[batch->count];
    dest->count = tuple->count;
    dest->flags = tuple->flags;
    dest->values = calloc(tuple->count, sizeof(eb_value));
    if (!dest->values) return -1;

    for (int i = 0; i < tuple->count; i++) {
        dest->values[i] = eb_value_copy(&tuple->values[i]);
    }

    batch->count++;
    return 0;
}

eb_tuple *eb_batch_get(eb_batch *batch, int index) {
    if (!batch || index < 0 || index >= batch->count) return NULL;
    return &batch->tuples[index];
}

/* ============================================================================
 * Expression Evaluation
 * ============================================================================ */

static eb_value eval_literal(eb_ast_node *node) {
    switch (node->type) {
        case AST_LITERAL_INT:
            return eb_value_int(node->u.int_val);
        case AST_LITERAL_FLOAT:
            return eb_value_float(node->u.float_val);
        case AST_LITERAL_STRING:
            return eb_value_string(node->u.str_val.str, node->u.str_val.len);
        case AST_LITERAL_BOOL:
            return eb_value_bool(node->u.bool_val);
        case AST_LITERAL_NULL:
            return eb_value_null();
        default:
            return eb_value_null();
    }
}

static eb_value eval_binary_op(eb_binary_op op, eb_value *left, eb_value *right) {
    if (left->is_null || right->is_null) return eb_value_null();

    /* Numeric operations */
    if (eb_type_is_numeric(left->type) && eb_type_is_numeric(right->type)) {
        double l = left->type == TYPE_DOUBLE || left->type == TYPE_REAL ?
                   left->v.f64 : (double)left->v.i64;
        double r = right->type == TYPE_DOUBLE || right->type == TYPE_REAL ?
                   right->v.f64 : (double)right->v.i64;

        switch (op) {
            case OP_ADD: return eb_value_float(l + r);
            case OP_SUB: return eb_value_float(l - r);
            case OP_MUL: return eb_value_float(l * r);
            case OP_DIV: return r != 0 ? eb_value_float(l / r) : eb_value_null();
            case OP_MOD: return r != 0 ? eb_value_float(fmod(l, r)) : eb_value_null();
            default: break;
        }
    }

    /* String concatenation */
    if (op == OP_CONCAT && eb_type_is_string(left->type) &&
        eb_type_is_string(right->type)) {
        size_t len = left->v.str.len + right->v.str.len;
        char *buf = malloc(len + 1);
        if (buf) {
            memcpy(buf, left->v.str.data, left->v.str.len);
            memcpy(buf + left->v.str.len, right->v.str.data, right->v.str.len);
            buf[len] = '\0';
            eb_value result = eb_value_string(buf, len);
            free(buf);
            return result;
        }
    }

    return eb_value_null();
}

static eb_value eval_compare(eb_compare_op op, eb_value *left, eb_value *right) {
    if (left->is_null || right->is_null) return eb_value_null();

    int cmp = eb_value_compare(left, right);

    switch (op) {
        case CMP_EQ: return eb_value_bool(cmp == 0);
        case CMP_NE: return eb_value_bool(cmp != 0);
        case CMP_LT: return eb_value_bool(cmp < 0);
        case CMP_LE: return eb_value_bool(cmp <= 0);
        case CMP_GT: return eb_value_bool(cmp > 0);
        case CMP_GE: return eb_value_bool(cmp >= 0);
        default: return eb_value_null();
    }
}

eb_value eb_eval_expr(eb_plan_expr *expr, eb_tuple *tuple,
                      eb_exec_context *ctx) {
    if (!expr || !expr->ast) return eb_value_null();

    eb_ast_node *node = expr->ast;

    switch (node->type) {
        case AST_LITERAL_INT:
        case AST_LITERAL_FLOAT:
        case AST_LITERAL_STRING:
        case AST_LITERAL_BOOL:
        case AST_LITERAL_NULL:
            return eval_literal(node);

        case AST_COLUMN_REF:
            if (expr->column_ref >= 0 && tuple) {
                return eb_value_copy(eb_tuple_get(tuple, expr->column_ref));
            }
            return eb_value_null();

        case AST_BINARY_OP: {
            eb_plan_expr left_expr = {.ast = node->u.binary.left};
            eb_plan_expr right_expr = {.ast = node->u.binary.right};
            eb_value left = eb_eval_expr(&left_expr, tuple, ctx);
            eb_value right = eb_eval_expr(&right_expr, tuple, ctx);
            eb_value result = eval_binary_op(node->u.binary.op, &left, &right);
            eb_value_free(&left);
            eb_value_free(&right);
            return result;
        }

        case AST_COMPARE: {
            eb_plan_expr left_expr = {.ast = node->u.compare.left};
            eb_plan_expr right_expr = {.ast = node->u.compare.right};
            eb_value left = eb_eval_expr(&left_expr, tuple, ctx);
            eb_value right = eb_eval_expr(&right_expr, tuple, ctx);
            eb_value result = eval_compare(node->u.compare.op, &left, &right);
            eb_value_free(&left);
            eb_value_free(&right);
            return result;
        }

        case AST_AND: {
            eb_plan_expr left_expr = {.ast = node->u.logical.left};
            eb_plan_expr right_expr = {.ast = node->u.logical.right};
            eb_value left = eb_eval_expr(&left_expr, tuple, ctx);
            if (!eb_value_is_true(&left)) {
                eb_value_free(&left);
                return eb_value_bool(false);
            }
            eb_value_free(&left);
            eb_value right = eb_eval_expr(&right_expr, tuple, ctx);
            bool result = eb_value_is_true(&right);
            eb_value_free(&right);
            return eb_value_bool(result);
        }

        case AST_OR: {
            eb_plan_expr left_expr = {.ast = node->u.logical.left};
            eb_plan_expr right_expr = {.ast = node->u.logical.right};
            eb_value left = eb_eval_expr(&left_expr, tuple, ctx);
            if (eb_value_is_true(&left)) {
                eb_value_free(&left);
                return eb_value_bool(true);
            }
            eb_value_free(&left);
            eb_value right = eb_eval_expr(&right_expr, tuple, ctx);
            bool result = eb_value_is_true(&right);
            eb_value_free(&right);
            return eb_value_bool(result);
        }

        case AST_NOT: {
            eb_plan_expr operand_expr = {.ast = node->u.not_expr.operand};
            eb_value operand = eb_eval_expr(&operand_expr, tuple, ctx);
            bool result = !eb_value_is_true(&operand);
            eb_value_free(&operand);
            return eb_value_bool(result);
        }

        case AST_IS_NULL: {
            eb_plan_expr operand_expr = {.ast = node->u.is_null.expr};
            eb_value operand = eb_eval_expr(&operand_expr, tuple, ctx);
            bool is_null = operand.is_null;
            eb_value_free(&operand);
            return eb_value_bool(node->u.is_null.negated ? !is_null : is_null);
        }

        case AST_PARAMETER:
            if (ctx && ctx->params && node->u.param.index >= 0 &&
                node->u.param.index < ctx->param_count) {
                return eb_value_copy(&ctx->params[node->u.param.index]);
            }
            return eb_value_null();

        default:
            return eb_value_null();
    }
}

bool eb_eval_predicate(eb_plan_expr *expr, eb_tuple *tuple,
                       eb_exec_context *ctx) {
    eb_value result = eb_eval_expr(expr, tuple, ctx);
    bool is_true = eb_value_is_true(&result);
    eb_value_free(&result);
    return is_true;
}

/* ============================================================================
 * Aggregate Functions
 * ============================================================================ */

void eb_agg_init(eb_agg_type type, eb_value *acc) {
    switch (type) {
        case AGG_COUNT:
            *acc = eb_value_int(0);
            break;
        case AGG_SUM:
        case AGG_AVG:
            *acc = eb_value_float(0.0);
            break;
        case AGG_MIN:
        case AGG_MAX:
            *acc = eb_value_null();
            break;
        default:
            *acc = eb_value_null();
            break;
    }
}

void eb_agg_update(eb_agg_type type, eb_value *acc, eb_value *val,
                   int64_t *count) {
    if (val->is_null) return;

    switch (type) {
        case AGG_COUNT:
            acc->v.i64++;
            break;

        case AGG_SUM:
        case AGG_AVG:
            if (eb_type_is_numeric(val->type)) {
                double v = val->type == TYPE_DOUBLE || val->type == TYPE_REAL ?
                          val->v.f64 : (double)val->v.i64;
                acc->v.f64 += v;
            }
            if (count) (*count)++;
            break;

        case AGG_MIN:
            if (acc->is_null || eb_value_compare(val, acc) < 0) {
                eb_value_free(acc);
                *acc = eb_value_copy(val);
            }
            break;

        case AGG_MAX:
            if (acc->is_null || eb_value_compare(val, acc) > 0) {
                eb_value_free(acc);
                *acc = eb_value_copy(val);
            }
            break;

        default:
            break;
    }
}

eb_value eb_agg_finalize(eb_agg_type type, eb_value *acc, int64_t count) {
    switch (type) {
        case AGG_AVG:
            if (count > 0) {
                return eb_value_float(acc->v.f64 / count);
            }
            return eb_value_null();
        default:
            return eb_value_copy(acc);
    }
}

/* ============================================================================
 * Executor Node Implementations
 * ============================================================================ */

/* Sequential scan */
static void seq_scan_init(eb_exec_node *node, eb_exec_context *ctx) {
    node->state.scan.current_page = 0;
    node->state.scan.current_slot = 0;
    node->state.scan.done = false;
    node->initialized = true;
}

static eb_batch *seq_scan_next(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->state.scan.done) return NULL;

    eb_batch *batch = eb_batch_create(EB_BATCH_SIZE);
    if (!batch) return NULL;

    eb_table_def *table = node->plan->u.scan.table;
    int col_count = table->column_count;

    /* Simulate reading data - in real implementation would read from storage */
    /* For now, return empty batch to signal end of data */
    node->state.scan.done = true;
    batch->end_of_data = true;

    return batch;
}

static void seq_scan_close(eb_exec_node *node, eb_exec_context *ctx) {
    node->initialized = false;
    node->exhausted = true;
}

/* Filter */
static void filter_init(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->left && node->left->init) {
        node->left->init(node->left, ctx);
    }
    node->initialized = true;
}

static eb_batch *filter_next(eb_exec_node *node, eb_exec_context *ctx) {
    if (!node->left) return NULL;

    eb_batch *input = node->left->next(node->left, ctx);
    if (!input) return NULL;

    eb_batch *output = eb_batch_create(EB_BATCH_SIZE);
    if (!output) {
        eb_batch_destroy(input);
        return NULL;
    }

    /* Apply filter predicates */
    for (int i = 0; i < input->count; i++) {
        eb_tuple *tuple = eb_batch_get(input, i);
        bool pass = true;

        for (int j = 0; j < node->plan->qual_count && pass; j++) {
            pass = eb_eval_predicate(node->plan->quals[j], tuple, ctx);
        }

        if (pass) {
            eb_batch_add(output, tuple);
        }
    }

    output->end_of_data = input->end_of_data;
    eb_batch_destroy(input);

    return output;
}

static void filter_close(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->left && node->left->close) {
        node->left->close(node->left, ctx);
    }
    node->initialized = false;
}

/* Project */
static void project_init(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->left && node->left->init) {
        node->left->init(node->left, ctx);
    }
    node->initialized = true;
}

static eb_batch *project_next(eb_exec_node *node, eb_exec_context *ctx) {
    if (!node->left) return NULL;

    eb_batch *input = node->left->next(node->left, ctx);
    if (!input) return NULL;

    eb_batch *output = eb_batch_create(EB_BATCH_SIZE);
    if (!output) {
        eb_batch_destroy(input);
        return NULL;
    }

    int target_count = node->plan->target_count;

    for (int i = 0; i < input->count; i++) {
        eb_tuple *in_tuple = eb_batch_get(input, i);
        eb_tuple *out_tuple = eb_tuple_create(target_count);

        for (int j = 0; j < target_count; j++) {
            eb_value val = eb_eval_expr(node->plan->targets[j].expr, in_tuple, ctx);
            eb_tuple_set(out_tuple, j, &val);
            eb_value_free(&val);
        }

        eb_batch_add(output, out_tuple);
        eb_tuple_destroy(out_tuple);
    }

    output->end_of_data = input->end_of_data;
    eb_batch_destroy(input);

    return output;
}

static void project_close(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->left && node->left->close) {
        node->left->close(node->left, ctx);
    }
    node->initialized = false;
}

/* Limit */
static void limit_init(eb_exec_node *node, eb_exec_context *ctx) {
    node->state.limit.returned = 0;
    node->state.limit.skipped = 0;
    if (node->left && node->left->init) {
        node->left->init(node->left, ctx);
    }
    node->initialized = true;
}

static eb_batch *limit_next(eb_exec_node *node, eb_exec_context *ctx) {
    if (!node->left) return NULL;

    int64_t limit = node->plan->u.limit.count;
    int64_t offset = node->plan->u.limit.offset;

    if (node->state.limit.returned >= limit) {
        return NULL;
    }

    eb_batch *output = eb_batch_create(EB_BATCH_SIZE);
    if (!output) return NULL;

    while (output->count < EB_BATCH_SIZE &&
           node->state.limit.returned < limit) {

        eb_batch *input = node->left->next(node->left, ctx);
        if (!input) {
            output->end_of_data = true;
            break;
        }

        for (int i = 0; i < input->count &&
             node->state.limit.returned < limit; i++) {

            /* Skip offset rows */
            if (node->state.limit.skipped < offset) {
                node->state.limit.skipped++;
                continue;
            }

            eb_batch_add(output, eb_batch_get(input, i));
            node->state.limit.returned++;
        }

        bool end = input->end_of_data;
        eb_batch_destroy(input);

        if (end) {
            output->end_of_data = true;
            break;
        }
    }

    if (node->state.limit.returned >= limit) {
        output->end_of_data = true;
    }

    return output;
}

static void limit_close(eb_exec_node *node, eb_exec_context *ctx) {
    if (node->left && node->left->close) {
        node->left->close(node->left, ctx);
    }
    node->initialized = false;
}

/* Create execution node from plan node */
static eb_exec_node *create_exec_node(eb_plan_node *plan) {
    if (!plan) return NULL;

    eb_exec_node *node = calloc(1, sizeof(eb_exec_node));
    if (!node) return NULL;

    node->plan = plan;

    /* Set up iterator functions based on plan type */
    switch (plan->type) {
        case PLAN_SEQ_SCAN:
        case PLAN_INDEX_SCAN:
            node->init = seq_scan_init;
            node->next = seq_scan_next;
            node->close = seq_scan_close;
            break;

        case PLAN_FILTER:
            node->init = filter_init;
            node->next = filter_next;
            node->close = filter_close;
            break;

        case PLAN_PROJECT:
            node->init = project_init;
            node->next = project_next;
            node->close = project_close;
            break;

        case PLAN_LIMIT:
            node->init = limit_init;
            node->next = limit_next;
            node->close = limit_close;
            break;

        default:
            /* Use generic implementations */
            node->init = filter_init;
            node->next = filter_next;
            node->close = filter_close;
            break;
    }

    /* Recursively create child nodes */
    if (plan->left) {
        node->left = create_exec_node(plan->left);
    }
    if (plan->right) {
        node->right = create_exec_node(plan->right);
    }

    return node;
}

static void destroy_exec_node(eb_exec_node *node) {
    if (!node) return;
    destroy_exec_node(node->left);
    destroy_exec_node(node->right);
    free(node);
}

/* ============================================================================
 * Executor API
 * ============================================================================ */

eb_executor *eb_executor_create(eb_catalog *catalog, eb_buffer_pool *buffer,
                                 eb_lsm *lsm) {
    eb_executor *exec = calloc(1, sizeof(eb_executor));
    if (!exec) return NULL;

    exec->ctx.catalog = catalog;
    exec->ctx.buffer = buffer;
    exec->ctx.lsm = lsm;
    exec->ctx.mem_limit = 64 * 1024 * 1024;  /* 64MB default */

    return exec;
}

void eb_executor_destroy(eb_executor *exec) {
    if (!exec) return;

    if (exec->root) {
        destroy_exec_node(exec->root);
    }

    if (exec->ctx.params) {
        for (int i = 0; i < exec->ctx.param_count; i++) {
            eb_value_free(&exec->ctx.params[i]);
        }
        free(exec->ctx.params);
    }

    free(exec);
}

int eb_executor_prepare(eb_executor *exec, eb_plan *plan) {
    if (!exec || !plan) return -1;

    exec->plan = plan;
    exec->root = create_exec_node(plan->root);
    if (!exec->root) return -1;

    exec->started = false;
    exec->finished = false;

    return 0;
}

int eb_executor_bind_param(eb_executor *exec, int index, eb_value *value) {
    if (!exec || index < 0) return -1;

    /* Grow param array if needed */
    if (index >= exec->ctx.param_count) {
        int new_count = index + 1;
        eb_value *new_params = realloc(exec->ctx.params,
                                       new_count * sizeof(eb_value));
        if (!new_params) return -1;

        for (int i = exec->ctx.param_count; i < new_count; i++) {
            new_params[i] = eb_value_null();
        }

        exec->ctx.params = new_params;
        exec->ctx.param_count = new_count;
    }

    eb_value_free(&exec->ctx.params[index]);
    exec->ctx.params[index] = eb_value_copy(value);

    return 0;
}

eb_batch *eb_executor_fetch(eb_executor *exec) {
    if (!exec || !exec->root || exec->finished) return NULL;

    if (!exec->started) {
        exec->root->init(exec->root, &exec->ctx);
        exec->started = true;
    }

    eb_batch *batch = exec->root->next(exec->root, &exec->ctx);

    if (!batch || batch->end_of_data) {
        exec->finished = true;
    }

    if (batch) {
        exec->ctx.rows_returned += batch->count;
    }

    return batch;
}

int eb_executor_execute(eb_executor *exec) {
    if (!exec || !exec->root) return -1;

    /* For DML, fetch all batches */
    int total_rows = 0;

    while (!exec->finished) {
        eb_batch *batch = eb_executor_fetch(exec);
        if (batch) {
            total_rows += batch->count;
            eb_batch_destroy(batch);
        }
    }

    return total_rows;
}

void eb_executor_close(eb_executor *exec) {
    if (!exec || !exec->root) return;

    if (exec->started) {
        exec->root->close(exec->root, &exec->ctx);
    }

    exec->started = false;
    exec->finished = true;
}

int eb_executor_column_count(eb_executor *exec) {
    if (!exec || !exec->plan || !exec->plan->root) return 0;
    return exec->plan->root->target_count;
}

const char *eb_executor_column_name(eb_executor *exec, int index) {
    if (!exec || !exec->plan || !exec->plan->root) return NULL;
    if (index < 0 || index >= exec->plan->root->target_count) return NULL;
    return exec->plan->root->targets[index].name;
}

eb_data_type eb_executor_column_type(eb_executor *exec, int index) {
    if (!exec || !exec->plan || !exec->plan->root) return TYPE_TEXT;
    if (index < 0 || index >= exec->plan->root->target_count) return TYPE_TEXT;
    if (exec->plan->root->targets[index].expr) {
        return exec->plan->root->targets[index].expr->result_type;
    }
    return TYPE_TEXT;
}

uint64_t eb_executor_affected_rows(eb_executor *exec) {
    if (!exec) return 0;
    return exec->ctx.rows_returned;
}

int eb_executor_error(eb_executor *exec) {
    if (!exec) return -1;
    return exec->ctx.error_code;
}

const char *eb_executor_error_msg(eb_executor *exec) {
    if (!exec) return "Invalid executor";
    return exec->ctx.error_msg;
}
