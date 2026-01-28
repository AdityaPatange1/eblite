/*
 * EBLite - Query Planner
 *
 * Cost-based query optimizer that converts AST to execution plans.
 */

#ifndef EBLITE_PLANNER_H
#define EBLITE_PLANNER_H

#include "../parser/ast.h"
#include "../catalog/catalog.h"
#include <stdint.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_plan eb_plan;
typedef struct eb_plan_node eb_plan_node;
typedef struct eb_planner eb_planner;

/* Plan node types */
typedef enum eb_plan_type {
    /* Scan operations */
    PLAN_SEQ_SCAN,          /* Sequential table scan */
    PLAN_INDEX_SCAN,        /* Index scan */
    PLAN_INDEX_ONLY_SCAN,   /* Covering index scan */

    /* Join operations */
    PLAN_NESTED_LOOP,       /* Nested loop join */
    PLAN_HASH_JOIN,         /* Hash join */
    PLAN_MERGE_JOIN,        /* Sort-merge join */

    /* Set operations */
    PLAN_UNION,
    PLAN_INTERSECT,
    PLAN_EXCEPT,

    /* Other operations */
    PLAN_FILTER,            /* Filter (WHERE) */
    PLAN_PROJECT,           /* Projection (SELECT list) */
    PLAN_SORT,              /* Sort (ORDER BY) */
    PLAN_GROUP,             /* Grouping (GROUP BY) */
    PLAN_AGGREGATE,         /* Aggregation */
    PLAN_LIMIT,             /* LIMIT/OFFSET */
    PLAN_UNIQUE,            /* DISTINCT */

    /* DML operations */
    PLAN_INSERT,
    PLAN_UPDATE,
    PLAN_DELETE,

    /* Utility */
    PLAN_RESULT,            /* Return constant result */
    PLAN_VALUES,            /* VALUES clause */
    PLAN_SUBQUERY,          /* Subquery execution */
} eb_plan_type;

/* Cost estimate */
typedef struct eb_cost {
    double startup;         /* Cost before first row */
    double total;           /* Total cost */
    double rows;            /* Estimated row count */
    double width;           /* Average row width */
} eb_cost;

/* Expression in plan */
typedef struct eb_plan_expr {
    eb_ast_node *ast;       /* Original AST expression */
    eb_data_type result_type;
    bool is_const;
    int column_ref;         /* If simple column reference */
} eb_plan_expr;

/* Target column in projection */
typedef struct eb_target {
    char *name;             /* Output column name */
    eb_plan_expr *expr;     /* Expression */
    int sort_key;           /* Sort key index (0 = not a sort key) */
    eb_order_dir sort_dir;
} eb_target;

/* Plan node */
struct eb_plan_node {
    eb_plan_type type;
    eb_cost cost;

    /* Child nodes */
    eb_plan_node *left;
    eb_plan_node *right;

    /* Common fields */
    eb_oid table_oid;       /* For scan nodes */
    eb_oid index_oid;       /* For index scans */

    /* Output columns */
    eb_target *targets;
    int target_count;

    /* Predicates */
    eb_plan_expr **quals;   /* Filter predicates */
    int qual_count;

    /* Type-specific data */
    union {
        /* Scan */
        struct {
            eb_table_def *table;
            eb_index_def *index;
            eb_plan_expr *start_key;
            eb_plan_expr *end_key;
            bool forward;
        } scan;

        /* Join */
        struct {
            eb_join_type join_type;
            eb_plan_expr *join_qual;
            eb_plan_expr **hash_keys;
            int hash_key_count;
        } join;

        /* Sort */
        struct {
            int *sort_keys;
            eb_order_dir *sort_dirs;
            eb_nulls_order *nulls_order;
            int key_count;
            size_t mem_limit;       /* Memory limit for sort */
        } sort;

        /* Group/Aggregate */
        struct {
            int *group_cols;
            int group_count;
            eb_plan_expr **agg_exprs;
            int agg_count;
        } group;

        /* Limit */
        struct {
            int64_t count;
            int64_t offset;
        } limit;

        /* Insert */
        struct {
            eb_table_def *table;
            int *col_map;           /* Target column indices */
            int col_count;
            eb_plan_node *values;
        } insert;

        /* Update */
        struct {
            eb_table_def *table;
            int *update_cols;
            eb_plan_expr **update_exprs;
            int update_count;
        } update;

        /* Delete */
        struct {
            eb_table_def *table;
        } delete_plan;
    } u;
};

/* Complete execution plan */
struct eb_plan {
    eb_plan_node *root;     /* Root of plan tree */
    eb_ast_type stmt_type;  /* Statement type */

    /* Parameter info */
    int param_count;
    eb_data_type *param_types;

    /* Resource estimates */
    size_t estimated_memory;
    double estimated_time;

    /* For EXPLAIN */
    char *explain_text;
};

/* Planner context */
struct eb_planner {
    eb_catalog *catalog;

    /* Configuration */
    bool enable_seq_scan;
    bool enable_index_scan;
    bool enable_hash_join;
    bool enable_merge_join;
    bool enable_nested_loop;
    size_t work_mem;            /* Memory for sorts/hashes */
    double seq_page_cost;       /* Cost to read sequential page */
    double random_page_cost;    /* Cost to read random page */
    double cpu_tuple_cost;      /* Cost to process tuple */
    double cpu_index_cost;      /* Cost per index entry */
    double cpu_operator_cost;   /* Cost per operator */

    /* Statistics */
    int plans_generated;
    int plans_rejected;
};

/* ============================================================================
 * Planner API
 * ============================================================================ */

/* Create/destroy planner */
eb_planner *eb_planner_create(eb_catalog *catalog);
void eb_planner_destroy(eb_planner *planner);

/* Configure planner */
void eb_planner_set_work_mem(eb_planner *planner, size_t bytes);
void eb_planner_enable_seq_scan(eb_planner *planner, bool enable);
void eb_planner_enable_index_scan(eb_planner *planner, bool enable);
void eb_planner_enable_hash_join(eb_planner *planner, bool enable);

/* Plan generation */
eb_plan *eb_planner_plan(eb_planner *planner, eb_ast_node *ast);
void eb_plan_destroy(eb_plan *plan);

/* Plan introspection */
const char *eb_plan_type_name(eb_plan_type type);
void eb_plan_print(eb_plan *plan);
char *eb_plan_explain(eb_plan *plan, bool analyze);

/* Cost estimation */
eb_cost eb_plan_estimate_cost(eb_planner *planner, eb_plan_node *node);
double eb_plan_estimate_rows(eb_planner *planner, eb_table_def *table,
                             eb_plan_expr *qual);
double eb_plan_selectivity(eb_planner *planner, eb_plan_expr *qual,
                           eb_table_def *table);

/* Plan manipulation */
eb_plan_node *eb_plan_node_create(eb_plan_type type);
void eb_plan_node_destroy(eb_plan_node *node);
eb_plan_node *eb_plan_add_filter(eb_plan_node *input, eb_plan_expr *qual);
eb_plan_node *eb_plan_add_sort(eb_plan_node *input, int *keys, int key_count);
eb_plan_node *eb_plan_add_limit(eb_plan_node *input, int64_t count, int64_t offset);

/* Expression utilities */
eb_plan_expr *eb_plan_expr_from_ast(eb_ast_node *ast, eb_table_def *table);
void eb_plan_expr_destroy(eb_plan_expr *expr);
bool eb_plan_expr_is_indexable(eb_plan_expr *expr, eb_index_def *index);
eb_plan_expr **eb_plan_extract_and_quals(eb_plan_expr *expr, int *count);

#endif /* EBLITE_PLANNER_H */
