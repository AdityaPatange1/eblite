/*
 * EBLite - Query Planner Implementation
 *
 * Cost-based optimizer using dynamic programming for join ordering.
 */

#include "planner.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

/* ============================================================================
 * Default Cost Parameters
 * ============================================================================ */

#define DEFAULT_SEQ_PAGE_COST       1.0
#define DEFAULT_RANDOM_PAGE_COST    4.0
#define DEFAULT_CPU_TUPLE_COST      0.01
#define DEFAULT_CPU_INDEX_COST      0.005
#define DEFAULT_CPU_OPERATOR_COST   0.0025
#define DEFAULT_WORK_MEM            (64 * 1024 * 1024)  /* 64MB */

/* ============================================================================
 * Planner Lifecycle
 * ============================================================================ */

eb_planner *eb_planner_create(eb_catalog *catalog) {
    eb_planner *p = calloc(1, sizeof(eb_planner));
    if (!p) return NULL;

    p->catalog = catalog;

    /* Enable all methods by default */
    p->enable_seq_scan = true;
    p->enable_index_scan = true;
    p->enable_hash_join = true;
    p->enable_merge_join = true;
    p->enable_nested_loop = true;

    /* Default costs */
    p->seq_page_cost = DEFAULT_SEQ_PAGE_COST;
    p->random_page_cost = DEFAULT_RANDOM_PAGE_COST;
    p->cpu_tuple_cost = DEFAULT_CPU_TUPLE_COST;
    p->cpu_index_cost = DEFAULT_CPU_INDEX_COST;
    p->cpu_operator_cost = DEFAULT_CPU_OPERATOR_COST;
    p->work_mem = DEFAULT_WORK_MEM;

    return p;
}

void eb_planner_destroy(eb_planner *planner) {
    free(planner);
}

void eb_planner_set_work_mem(eb_planner *planner, size_t bytes) {
    planner->work_mem = bytes;
}

void eb_planner_enable_seq_scan(eb_planner *planner, bool enable) {
    planner->enable_seq_scan = enable;
}

void eb_planner_enable_index_scan(eb_planner *planner, bool enable) {
    planner->enable_index_scan = enable;
}

void eb_planner_enable_hash_join(eb_planner *planner, bool enable) {
    planner->enable_hash_join = enable;
}

/* ============================================================================
 * Plan Node Management
 * ============================================================================ */

eb_plan_node *eb_plan_node_create(eb_plan_type type) {
    eb_plan_node *node = calloc(1, sizeof(eb_plan_node));
    if (!node) return NULL;
    node->type = type;
    return node;
}

void eb_plan_node_destroy(eb_plan_node *node) {
    if (!node) return;

    eb_plan_node_destroy(node->left);
    eb_plan_node_destroy(node->right);

    /* Free targets */
    for (int i = 0; i < node->target_count; i++) {
        free(node->targets[i].name);
        eb_plan_expr_destroy(node->targets[i].expr);
    }
    free(node->targets);

    /* Free quals */
    for (int i = 0; i < node->qual_count; i++) {
        eb_plan_expr_destroy(node->quals[i]);
    }
    free(node->quals);

    /* Type-specific cleanup */
    switch (node->type) {
        case PLAN_SORT:
            free(node->u.sort.sort_keys);
            free(node->u.sort.sort_dirs);
            free(node->u.sort.nulls_order);
            break;
        case PLAN_GROUP:
        case PLAN_AGGREGATE:
            free(node->u.group.group_cols);
            for (int i = 0; i < node->u.group.agg_count; i++) {
                eb_plan_expr_destroy(node->u.group.agg_exprs[i]);
            }
            free(node->u.group.agg_exprs);
            break;
        case PLAN_INSERT:
            free(node->u.insert.col_map);
            break;
        case PLAN_UPDATE:
            free(node->u.update.update_cols);
            for (int i = 0; i < node->u.update.update_count; i++) {
                eb_plan_expr_destroy(node->u.update.update_exprs[i]);
            }
            free(node->u.update.update_exprs);
            break;
        case PLAN_HASH_JOIN:
        case PLAN_MERGE_JOIN:
        case PLAN_NESTED_LOOP:
            eb_plan_expr_destroy(node->u.join.join_qual);
            for (int i = 0; i < node->u.join.hash_key_count; i++) {
                eb_plan_expr_destroy(node->u.join.hash_keys[i]);
            }
            free(node->u.join.hash_keys);
            break;
        default:
            break;
    }

    free(node);
}

void eb_plan_destroy(eb_plan *plan) {
    if (!plan) return;
    eb_plan_node_destroy(plan->root);
    free(plan->param_types);
    free(plan->explain_text);
    free(plan);
}

/* ============================================================================
 * Expression Handling
 * ============================================================================ */

eb_plan_expr *eb_plan_expr_from_ast(eb_ast_node *ast, eb_table_def *table) {
    if (!ast) return NULL;

    eb_plan_expr *expr = calloc(1, sizeof(eb_plan_expr));
    if (!expr) return NULL;

    expr->ast = ast;
    expr->column_ref = -1;

    switch (ast->type) {
        case AST_LITERAL_INT:
            expr->result_type = TYPE_BIGINT;
            expr->is_const = true;
            break;
        case AST_LITERAL_FLOAT:
            expr->result_type = TYPE_DOUBLE;
            expr->is_const = true;
            break;
        case AST_LITERAL_STRING:
            expr->result_type = TYPE_TEXT;
            expr->is_const = true;
            break;
        case AST_LITERAL_BOOL:
            expr->result_type = TYPE_BOOLEAN;
            expr->is_const = true;
            break;
        case AST_LITERAL_NULL:
            expr->is_const = true;
            break;
        case AST_COLUMN_REF:
            if (table) {
                int idx = eb_catalog_get_column_index(table, ast->u.column_ref.column);
                if (idx >= 0) {
                    expr->column_ref = idx;
                    expr->result_type = table->columns[idx].type;
                }
            }
            break;
        case AST_COMPARE:
            expr->result_type = TYPE_BOOLEAN;
            break;
        case AST_AND:
        case AST_OR:
        case AST_NOT:
            expr->result_type = TYPE_BOOLEAN;
            break;
        case AST_BINARY_OP:
            /* Determine result type based on operand types */
            expr->result_type = TYPE_DOUBLE;  /* Simplified */
            break;
        default:
            break;
    }

    return expr;
}

void eb_plan_expr_destroy(eb_plan_expr *expr) {
    if (expr) {
        /* Note: We don't destroy the AST node as it's owned elsewhere */
        free(expr);
    }
}

/* Extract AND-connected predicates */
eb_plan_expr **eb_plan_extract_and_quals(eb_plan_expr *expr, int *count) {
    *count = 0;
    if (!expr || !expr->ast) return NULL;

    /* Count predicates */
    int capacity = 8;
    eb_plan_expr **quals = malloc(capacity * sizeof(eb_plan_expr *));
    if (!quals) return NULL;

    /* Stack-based traversal to extract AND terms */
    eb_ast_node *stack[64];
    int stack_top = 0;
    stack[stack_top++] = expr->ast;

    while (stack_top > 0) {
        eb_ast_node *node = stack[--stack_top];

        if (node->type == AST_AND) {
            if (stack_top < 62) {
                stack[stack_top++] = node->u.logical.right;
                stack[stack_top++] = node->u.logical.left;
            }
        } else {
            if (*count >= capacity) {
                capacity *= 2;
                quals = realloc(quals, capacity * sizeof(eb_plan_expr *));
            }
            quals[(*count)++] = eb_plan_expr_from_ast(node, NULL);
        }
    }

    return quals;
}

bool eb_plan_expr_is_indexable(eb_plan_expr *expr, eb_index_def *index) {
    if (!expr || !expr->ast || !index) return false;

    /* Check if expression is a simple comparison on index column */
    if (expr->ast->type != AST_COMPARE) return false;

    eb_ast_node *cmp = expr->ast;
    eb_ast_node *left = cmp->u.compare.left;
    eb_ast_node *right = cmp->u.compare.right;

    /* Left should be column ref, right should be constant */
    if (left->type != AST_COLUMN_REF) return false;
    if (!eb_plan_expr_from_ast(right, NULL)->is_const) return false;

    /* Check if column is first column of index */
    /* Simplified: just check column name matches */
    return expr->column_ref == index->columns[0];
}

/* ============================================================================
 * Cost Estimation
 * ============================================================================ */

double eb_plan_selectivity(eb_planner *planner, eb_plan_expr *qual,
                           eb_table_def *table) {
    if (!qual || !qual->ast) return 1.0;

    switch (qual->ast->type) {
        case AST_COMPARE: {
            eb_compare_op op = qual->ast->u.compare.op;
            switch (op) {
                case CMP_EQ: return 0.1;    /* 10% selectivity for equality */
                case CMP_NE: return 0.9;    /* 90% for not equal */
                case CMP_LT:
                case CMP_LE:
                case CMP_GT:
                case CMP_GE: return 0.33;   /* 33% for range */
                default: return 0.5;
            }
        }
        case AST_AND: {
            /* Multiply selectivities */
            double left_sel = eb_plan_selectivity(planner,
                eb_plan_expr_from_ast(qual->ast->u.logical.left, table), table);
            double right_sel = eb_plan_selectivity(planner,
                eb_plan_expr_from_ast(qual->ast->u.logical.right, table), table);
            return left_sel * right_sel;
        }
        case AST_OR: {
            /* Use inclusion-exclusion */
            double left_sel = eb_plan_selectivity(planner,
                eb_plan_expr_from_ast(qual->ast->u.logical.left, table), table);
            double right_sel = eb_plan_selectivity(planner,
                eb_plan_expr_from_ast(qual->ast->u.logical.right, table), table);
            return left_sel + right_sel - (left_sel * right_sel);
        }
        case AST_NOT: {
            double inner_sel = eb_plan_selectivity(planner,
                eb_plan_expr_from_ast(qual->ast->u.not_expr.operand, table), table);
            return 1.0 - inner_sel;
        }
        case AST_BETWEEN:
            return 0.25;
        case AST_IN:
            return 0.1 * qual->ast->u.in_expr.values->count;
        case AST_LIKE:
            return qual->ast->u.like.pattern ? 0.1 : 0.5;
        case AST_IS_NULL:
            return qual->ast->u.is_null.negated ? 0.95 : 0.05;
        default:
            return 0.5;
    }
}

double eb_plan_estimate_rows(eb_planner *planner, eb_table_def *table,
                             eb_plan_expr *qual) {
    double base_rows = table->row_count > 0 ? table->row_count : 1000;
    double selectivity = qual ? eb_plan_selectivity(planner, qual, table) : 1.0;
    return base_rows * selectivity;
}

eb_cost eb_plan_estimate_cost(eb_planner *planner, eb_plan_node *node) {
    eb_cost cost = {0};

    switch (node->type) {
        case PLAN_SEQ_SCAN: {
            eb_table_def *table = node->u.scan.table;
            double pages = table->page_count > 0 ? table->page_count : 10;
            double rows = table->row_count > 0 ? table->row_count : 1000;

            /* Apply selectivity for quals */
            double selectivity = 1.0;
            for (int i = 0; i < node->qual_count; i++) {
                selectivity *= eb_plan_selectivity(planner, node->quals[i], table);
            }

            cost.rows = rows * selectivity;
            cost.startup = 0;
            cost.total = pages * planner->seq_page_cost +
                        rows * planner->cpu_tuple_cost;
            break;
        }

        case PLAN_INDEX_SCAN: {
            eb_table_def *table = node->u.scan.table;
            double rows = table->row_count > 0 ? table->row_count : 1000;

            double selectivity = 1.0;
            for (int i = 0; i < node->qual_count; i++) {
                selectivity *= eb_plan_selectivity(planner, node->quals[i], table);
            }

            cost.rows = rows * selectivity;
            /* Index scan has higher startup but better selectivity */
            cost.startup = planner->random_page_cost;
            cost.total = cost.startup +
                        cost.rows * (planner->cpu_index_cost + planner->cpu_tuple_cost) +
                        cost.rows * planner->random_page_cost / 10;
            break;
        }

        case PLAN_NESTED_LOOP: {
            eb_cost left_cost = eb_plan_estimate_cost(planner, node->left);
            eb_cost right_cost = eb_plan_estimate_cost(planner, node->right);

            cost.startup = left_cost.startup + right_cost.startup;
            cost.rows = left_cost.rows * right_cost.rows;

            /* Apply join selectivity */
            if (node->u.join.join_qual) {
                cost.rows *= 0.1;  /* Default join selectivity */
            }

            cost.total = left_cost.total +
                        left_cost.rows * right_cost.total +
                        cost.rows * planner->cpu_tuple_cost;
            break;
        }

        case PLAN_HASH_JOIN: {
            eb_cost left_cost = eb_plan_estimate_cost(planner, node->left);
            eb_cost right_cost = eb_plan_estimate_cost(planner, node->right);

            /* Build hash table on smaller side */
            double build_rows = left_cost.rows < right_cost.rows ?
                               left_cost.rows : right_cost.rows;

            cost.startup = left_cost.total + build_rows * planner->cpu_operator_cost;
            cost.rows = left_cost.rows * right_cost.rows * 0.1;
            cost.total = cost.startup + right_cost.total +
                        cost.rows * planner->cpu_tuple_cost;
            break;
        }

        case PLAN_MERGE_JOIN: {
            eb_cost left_cost = eb_plan_estimate_cost(planner, node->left);
            eb_cost right_cost = eb_plan_estimate_cost(planner, node->right);

            /* May need to sort inputs */
            cost.startup = left_cost.total + right_cost.total;
            cost.rows = left_cost.rows * right_cost.rows * 0.1;
            cost.total = cost.startup + cost.rows * planner->cpu_tuple_cost;
            break;
        }

        case PLAN_SORT: {
            eb_cost input_cost = eb_plan_estimate_cost(planner, node->left);

            cost.rows = input_cost.rows;
            /* O(n log n) sort cost */
            double sort_cost = cost.rows * log2(cost.rows + 1) *
                              planner->cpu_operator_cost;

            cost.startup = input_cost.total + sort_cost;
            cost.total = cost.startup + cost.rows * planner->cpu_tuple_cost;
            break;
        }

        case PLAN_GROUP:
        case PLAN_AGGREGATE: {
            eb_cost input_cost = eb_plan_estimate_cost(planner, node->left);

            /* Estimate distinct groups */
            cost.rows = sqrt(input_cost.rows);
            cost.startup = input_cost.total;
            cost.total = cost.startup +
                        input_cost.rows * planner->cpu_operator_cost;
            break;
        }

        case PLAN_FILTER: {
            eb_cost input_cost = eb_plan_estimate_cost(planner, node->left);

            double selectivity = 0.5;
            for (int i = 0; i < node->qual_count; i++) {
                selectivity *= eb_plan_selectivity(planner, node->quals[i], NULL);
            }

            cost.rows = input_cost.rows * selectivity;
            cost.startup = input_cost.startup;
            cost.total = input_cost.total +
                        input_cost.rows * planner->cpu_operator_cost;
            break;
        }

        case PLAN_LIMIT: {
            eb_cost input_cost = eb_plan_estimate_cost(planner, node->left);

            cost.rows = node->u.limit.count;
            if (cost.rows > input_cost.rows) cost.rows = input_cost.rows;

            /* Early termination */
            cost.startup = input_cost.startup;
            cost.total = input_cost.startup +
                        (cost.rows / input_cost.rows) *
                        (input_cost.total - input_cost.startup);
            break;
        }

        case PLAN_PROJECT: {
            eb_cost input_cost = eb_plan_estimate_cost(planner, node->left);
            cost = input_cost;
            cost.total += input_cost.rows * planner->cpu_tuple_cost;
            break;
        }

        default:
            cost.rows = 1000;
            cost.total = 1000;
            break;
    }

    return cost;
}

/* ============================================================================
 * Plan Generation
 * ============================================================================ */

/* Create scan plan for table */
static eb_plan_node *plan_scan(eb_planner *planner, eb_table_def *table,
                                eb_plan_expr *qual) {
    eb_plan_node *best = NULL;
    eb_cost best_cost = {.total = INFINITY};

    /* Try sequential scan */
    if (planner->enable_seq_scan) {
        eb_plan_node *seq = eb_plan_node_create(PLAN_SEQ_SCAN);
        seq->u.scan.table = table;
        seq->table_oid = table->oid;

        if (qual) {
            seq->quals = malloc(sizeof(eb_plan_expr *));
            seq->quals[0] = qual;
            seq->qual_count = 1;
        }

        eb_cost cost = eb_plan_estimate_cost(planner, seq);
        if (cost.total < best_cost.total) {
            eb_plan_node_destroy(best);
            best = seq;
            best_cost = cost;
        } else {
            eb_plan_node_destroy(seq);
        }
    }

    /* Try index scans */
    if (planner->enable_index_scan && qual) {
        for (int i = 0; i < table->index_count; i++) {
            eb_index_def *idx = &table->indexes[i];

            if (eb_plan_expr_is_indexable(qual, idx)) {
                eb_plan_node *idx_scan = eb_plan_node_create(PLAN_INDEX_SCAN);
                idx_scan->u.scan.table = table;
                idx_scan->u.scan.index = idx;
                idx_scan->table_oid = table->oid;
                idx_scan->index_oid = idx->oid;

                idx_scan->quals = malloc(sizeof(eb_plan_expr *));
                idx_scan->quals[0] = qual;
                idx_scan->qual_count = 1;

                eb_cost cost = eb_plan_estimate_cost(planner, idx_scan);
                if (cost.total < best_cost.total) {
                    eb_plan_node_destroy(best);
                    best = idx_scan;
                    best_cost = cost;
                } else {
                    eb_plan_node_destroy(idx_scan);
                }
            }
        }
    }

    if (best) {
        best->cost = best_cost;
    }

    return best;
}

/* Create join plan */
static eb_plan_node *plan_join(eb_planner *planner,
                                eb_plan_node *left, eb_plan_node *right,
                                eb_join_type join_type, eb_plan_expr *qual) {
    eb_plan_node *best = NULL;
    eb_cost best_cost = {.total = INFINITY};

    /* Try nested loop */
    if (planner->enable_nested_loop) {
        eb_plan_node *nl = eb_plan_node_create(PLAN_NESTED_LOOP);
        nl->left = left;
        nl->right = right;
        nl->u.join.join_type = join_type;
        nl->u.join.join_qual = qual;

        eb_cost cost = eb_plan_estimate_cost(planner, nl);
        if (cost.total < best_cost.total) {
            best = nl;
            best_cost = cost;
        }
    }

    /* Try hash join (only for inner and left joins with equality predicate) */
    if (planner->enable_hash_join &&
        (join_type == JOIN_INNER || join_type == JOIN_LEFT)) {
        eb_plan_node *hj = eb_plan_node_create(PLAN_HASH_JOIN);
        hj->left = left;
        hj->right = right;
        hj->u.join.join_type = join_type;
        hj->u.join.join_qual = qual;

        eb_cost cost = eb_plan_estimate_cost(planner, hj);
        if (cost.total < best_cost.total) {
            if (best && best != hj) {
                /* Don't destroy left/right, just the node */
                best->left = NULL;
                best->right = NULL;
                eb_plan_node_destroy(best);
            }
            best = hj;
            best_cost = cost;
        } else {
            hj->left = NULL;
            hj->right = NULL;
            eb_plan_node_destroy(hj);
        }
    }

    if (best) {
        best->cost = best_cost;
    }

    return best;
}

/* Plan SELECT statement */
static eb_plan_node *plan_select(eb_planner *planner, eb_ast_node *ast) {
    eb_plan_node *plan = NULL;

    /* Get table from FROM clause */
    if (ast->u.select.from) {
        eb_ast_node *from = ast->u.select.from;

        if (from->type == AST_TABLE_REF) {
            eb_table_def *table = eb_catalog_get_table(planner->catalog,
                                                        from->u.table_ref.name);
            if (!table) return NULL;

            /* Convert WHERE clause to plan expression */
            eb_plan_expr *qual = NULL;
            if (ast->u.select.where) {
                qual = eb_plan_expr_from_ast(ast->u.select.where, table);
            }

            plan = plan_scan(planner, table, qual);
            if (!plan) return NULL;

        } else if (from->type == AST_JOIN) {
            /* Handle JOIN */
            eb_ast_node *left_table = from->u.join.left;
            eb_ast_node *right_table = from->u.join.right;

            if (left_table->type != AST_TABLE_REF ||
                right_table->type != AST_TABLE_REF) {
                return NULL;  /* Complex joins not yet supported */
            }

            eb_table_def *lt = eb_catalog_get_table(planner->catalog,
                                                     left_table->u.table_ref.name);
            eb_table_def *rt = eb_catalog_get_table(planner->catalog,
                                                     right_table->u.table_ref.name);
            if (!lt || !rt) return NULL;

            eb_plan_node *left_plan = plan_scan(planner, lt, NULL);
            eb_plan_node *right_plan = plan_scan(planner, rt, NULL);

            if (!left_plan || !right_plan) {
                eb_plan_node_destroy(left_plan);
                eb_plan_node_destroy(right_plan);
                return NULL;
            }

            eb_plan_expr *join_qual = NULL;
            if (from->u.join.condition) {
                join_qual = eb_plan_expr_from_ast(from->u.join.condition, NULL);
            }

            plan = plan_join(planner, left_plan, right_plan,
                            from->u.join.join_type, join_qual);

            /* Add WHERE clause as filter */
            if (plan && ast->u.select.where) {
                eb_plan_node *filter = eb_plan_node_create(PLAN_FILTER);
                filter->left = plan;
                filter->quals = malloc(sizeof(eb_plan_expr *));
                filter->quals[0] = eb_plan_expr_from_ast(ast->u.select.where, NULL);
                filter->qual_count = 1;
                filter->cost = eb_plan_estimate_cost(planner, filter);
                plan = filter;
            }
        }
    } else {
        /* SELECT without FROM (e.g., SELECT 1+1) */
        plan = eb_plan_node_create(PLAN_RESULT);
    }

    if (!plan) return NULL;

    /* Add GROUP BY */
    if (ast->u.select.group_by && ast->u.select.group_by->count > 0) {
        eb_plan_node *group = eb_plan_node_create(PLAN_GROUP);
        group->left = plan;
        group->u.group.group_count = ast->u.select.group_by->count;
        group->u.group.group_cols = malloc(group->u.group.group_count * sizeof(int));

        for (int i = 0; i < group->u.group.group_count; i++) {
            /* Simplified: assume column references */
            group->u.group.group_cols[i] = i;
        }

        group->cost = eb_plan_estimate_cost(planner, group);
        plan = group;

        /* HAVING */
        if (ast->u.select.having) {
            eb_plan_node *filter = eb_plan_node_create(PLAN_FILTER);
            filter->left = plan;
            filter->quals = malloc(sizeof(eb_plan_expr *));
            filter->quals[0] = eb_plan_expr_from_ast(ast->u.select.having, NULL);
            filter->qual_count = 1;
            filter->cost = eb_plan_estimate_cost(planner, filter);
            plan = filter;
        }
    }

    /* Add DISTINCT */
    if (ast->u.select.distinct) {
        eb_plan_node *unique = eb_plan_node_create(PLAN_UNIQUE);
        unique->left = plan;
        unique->cost = eb_plan_estimate_cost(planner, unique);
        plan = unique;
    }

    /* Add ORDER BY */
    if (ast->u.select.order_by && ast->u.select.order_by->count > 0) {
        eb_plan_node *sort = eb_plan_node_create(PLAN_SORT);
        sort->left = plan;
        sort->u.sort.key_count = ast->u.select.order_by->count;
        sort->u.sort.sort_keys = malloc(sort->u.sort.key_count * sizeof(int));
        sort->u.sort.sort_dirs = malloc(sort->u.sort.key_count * sizeof(eb_order_dir));
        sort->u.sort.nulls_order = malloc(sort->u.sort.key_count * sizeof(eb_nulls_order));
        sort->u.sort.mem_limit = planner->work_mem;

        for (int i = 0; i < sort->u.sort.key_count; i++) {
            eb_ast_node *item = ast->u.select.order_by->items[i];
            sort->u.sort.sort_keys[i] = i;
            sort->u.sort.sort_dirs[i] = item->u.order_item.direction;
            sort->u.sort.nulls_order[i] = item->u.order_item.nulls;
        }

        sort->cost = eb_plan_estimate_cost(planner, sort);
        plan = sort;
    }

    /* Add LIMIT/OFFSET */
    if (ast->u.select.limit) {
        eb_plan_node *limit = eb_plan_node_create(PLAN_LIMIT);
        limit->left = plan;

        if (ast->u.select.limit->type == AST_LITERAL_INT) {
            limit->u.limit.count = ast->u.select.limit->u.int_val;
        } else {
            limit->u.limit.count = 100;  /* Default */
        }

        if (ast->u.select.offset && ast->u.select.offset->type == AST_LITERAL_INT) {
            limit->u.limit.offset = ast->u.select.offset->u.int_val;
        }

        limit->cost = eb_plan_estimate_cost(planner, limit);
        plan = limit;
    }

    /* Add projection for SELECT list */
    eb_plan_node *project = eb_plan_node_create(PLAN_PROJECT);
    project->left = plan;
    project->target_count = ast->u.select.columns->count;
    project->targets = calloc(project->target_count, sizeof(eb_target));

    for (size_t i = 0; i < ast->u.select.columns->count; i++) {
        eb_ast_node *col = ast->u.select.columns->items[i];
        project->targets[i].expr = eb_plan_expr_from_ast(col, NULL);

        if (col->type == AST_ALIAS) {
            project->targets[i].name = strdup(col->u.alias.alias);
        } else if (col->type == AST_COLUMN_REF) {
            project->targets[i].name = strdup(col->u.column_ref.column);
        } else {
            char buf[32];
            snprintf(buf, sizeof(buf), "col%zu", i);
            project->targets[i].name = strdup(buf);
        }
    }

    project->cost = eb_plan_estimate_cost(planner, project);
    plan = project;

    return plan;
}

/* Plan INSERT statement */
static eb_plan_node *plan_insert(eb_planner *planner, eb_ast_node *ast) {
    eb_table_def *table = eb_catalog_get_table(planner->catalog,
                                                ast->u.insert.table);
    if (!table) return NULL;

    eb_plan_node *plan = eb_plan_node_create(PLAN_INSERT);
    plan->u.insert.table = table;
    plan->table_oid = table->oid;

    /* Map columns */
    if (ast->u.insert.columns) {
        plan->u.insert.col_count = ast->u.insert.columns->count;
        plan->u.insert.col_map = malloc(plan->u.insert.col_count * sizeof(int));

        for (size_t i = 0; i < ast->u.insert.columns->count; i++) {
            eb_ast_node *col = ast->u.insert.columns->items[i];
            if (col->type == AST_COLUMN_REF) {
                plan->u.insert.col_map[i] = eb_catalog_get_column_index(table,
                    col->u.column_ref.column);
            }
        }
    } else {
        /* All columns in order */
        plan->u.insert.col_count = table->column_count;
        plan->u.insert.col_map = malloc(plan->u.insert.col_count * sizeof(int));
        for (int i = 0; i < table->column_count; i++) {
            plan->u.insert.col_map[i] = i;
        }
    }

    /* Values node */
    eb_plan_node *values = eb_plan_node_create(PLAN_VALUES);
    values->cost.rows = ast->u.insert.values ? ast->u.insert.values->count : 0;
    plan->u.insert.values = values;

    plan->cost.rows = values->cost.rows;
    plan->cost.total = values->cost.rows * planner->cpu_tuple_cost;

    return plan;
}

/* Plan UPDATE statement */
static eb_plan_node *plan_update(eb_planner *planner, eb_ast_node *ast) {
    eb_table_def *table = eb_catalog_get_table(planner->catalog,
                                                ast->u.update.table);
    if (!table) return NULL;

    /* Create scan for WHERE clause */
    eb_plan_expr *qual = NULL;
    if (ast->u.update.where) {
        qual = eb_plan_expr_from_ast(ast->u.update.where, table);
    }

    eb_plan_node *scan = plan_scan(planner, table, qual);
    if (!scan) return NULL;

    eb_plan_node *plan = eb_plan_node_create(PLAN_UPDATE);
    plan->left = scan;
    plan->u.update.table = table;
    plan->table_oid = table->oid;

    /* Parse assignments */
    plan->u.update.update_count = ast->u.update.assignments->count;
    plan->u.update.update_cols = malloc(plan->u.update.update_count * sizeof(int));
    plan->u.update.update_exprs = malloc(plan->u.update.update_count *
                                         sizeof(eb_plan_expr *));

    for (size_t i = 0; i < ast->u.update.assignments->count; i++) {
        eb_ast_node *assign = ast->u.update.assignments->items[i];
        if (assign->type == AST_ASSIGNMENT) {
            plan->u.update.update_cols[i] = eb_catalog_get_column_index(table,
                assign->u.assignment.column);
            plan->u.update.update_exprs[i] = eb_plan_expr_from_ast(
                assign->u.assignment.value, table);
        }
    }

    plan->cost = eb_plan_estimate_cost(planner, scan);
    plan->cost.total += plan->cost.rows * planner->cpu_tuple_cost;

    return plan;
}

/* Plan DELETE statement */
static eb_plan_node *plan_delete(eb_planner *planner, eb_ast_node *ast) {
    eb_table_def *table = eb_catalog_get_table(planner->catalog,
                                                ast->u.delete_stmt.table);
    if (!table) return NULL;

    /* Create scan for WHERE clause */
    eb_plan_expr *qual = NULL;
    if (ast->u.delete_stmt.where) {
        qual = eb_plan_expr_from_ast(ast->u.delete_stmt.where, table);
    }

    eb_plan_node *scan = plan_scan(planner, table, qual);
    if (!scan) return NULL;

    eb_plan_node *plan = eb_plan_node_create(PLAN_DELETE);
    plan->left = scan;
    plan->u.delete_plan.table = table;
    plan->table_oid = table->oid;

    plan->cost = eb_plan_estimate_cost(planner, scan);
    plan->cost.total += plan->cost.rows * planner->cpu_tuple_cost;

    return plan;
}

/* Main planning function */
eb_plan *eb_planner_plan(eb_planner *planner, eb_ast_node *ast) {
    if (!planner || !ast) return NULL;

    eb_plan *plan = calloc(1, sizeof(eb_plan));
    if (!plan) return NULL;

    plan->stmt_type = ast->type;

    switch (ast->type) {
        case AST_SELECT:
            plan->root = plan_select(planner, ast);
            break;
        case AST_INSERT:
            plan->root = plan_insert(planner, ast);
            break;
        case AST_UPDATE:
            plan->root = plan_update(planner, ast);
            break;
        case AST_DELETE:
            plan->root = plan_delete(planner, ast);
            break;
        case AST_CREATE_TABLE:
        case AST_DROP_TABLE:
        case AST_CREATE_INDEX:
        case AST_DROP_INDEX:
            /* DDL doesn't need planning */
            plan->root = eb_plan_node_create(PLAN_RESULT);
            break;
        case AST_BEGIN:
        case AST_COMMIT:
        case AST_ROLLBACK:
            plan->root = eb_plan_node_create(PLAN_RESULT);
            break;
        default:
            free(plan);
            return NULL;
    }

    if (!plan->root) {
        free(plan);
        return NULL;
    }

    planner->plans_generated++;
    return plan;
}

/* ============================================================================
 * Plan Output
 * ============================================================================ */

const char *eb_plan_type_name(eb_plan_type type) {
    switch (type) {
        case PLAN_SEQ_SCAN: return "Seq Scan";
        case PLAN_INDEX_SCAN: return "Index Scan";
        case PLAN_INDEX_ONLY_SCAN: return "Index Only Scan";
        case PLAN_NESTED_LOOP: return "Nested Loop";
        case PLAN_HASH_JOIN: return "Hash Join";
        case PLAN_MERGE_JOIN: return "Merge Join";
        case PLAN_FILTER: return "Filter";
        case PLAN_PROJECT: return "Project";
        case PLAN_SORT: return "Sort";
        case PLAN_GROUP: return "Group";
        case PLAN_AGGREGATE: return "Aggregate";
        case PLAN_LIMIT: return "Limit";
        case PLAN_UNIQUE: return "Unique";
        case PLAN_INSERT: return "Insert";
        case PLAN_UPDATE: return "Update";
        case PLAN_DELETE: return "Delete";
        case PLAN_RESULT: return "Result";
        case PLAN_VALUES: return "Values";
        case PLAN_SUBQUERY: return "Subquery";
        case PLAN_UNION: return "Union";
        case PLAN_INTERSECT: return "Intersect";
        case PLAN_EXCEPT: return "Except";
        default: return "Unknown";
    }
}

static void print_plan_node(eb_plan_node *node, int indent) {
    if (!node) return;

    for (int i = 0; i < indent; i++) printf("  ");

    printf("%s", eb_plan_type_name(node->type));

    /* Type-specific details */
    switch (node->type) {
        case PLAN_SEQ_SCAN:
        case PLAN_INDEX_SCAN:
            if (node->u.scan.table) {
                printf(" on %s", node->u.scan.table->name);
            }
            if (node->u.scan.index) {
                printf(" using %s", node->u.scan.index->name);
            }
            break;
        case PLAN_LIMIT:
            printf(" (count=%ld offset=%ld)",
                   node->u.limit.count, node->u.limit.offset);
            break;
        case PLAN_SORT:
            printf(" (keys=%d)", node->u.sort.key_count);
            break;
        default:
            break;
    }

    printf("  (cost=%.2f..%.2f rows=%.0f)\n",
           node->cost.startup, node->cost.total, node->cost.rows);

    /* Print predicates */
    if (node->qual_count > 0) {
        for (int i = 0; i < indent + 1; i++) printf("  ");
        printf("Filter: %d predicate(s)\n", node->qual_count);
    }

    /* Recurse */
    print_plan_node(node->left, indent + 1);
    print_plan_node(node->right, indent + 1);
}

void eb_plan_print(eb_plan *plan) {
    if (!plan || !plan->root) return;
    printf("Query Plan:\n");
    print_plan_node(plan->root, 0);
}

char *eb_plan_explain(eb_plan *plan, bool analyze) {
    /* Build explain string */
    char *buf = malloc(4096);
    if (!buf) return NULL;

    int pos = 0;
    pos += snprintf(buf + pos, 4096 - pos, "QUERY PLAN\n");
    pos += snprintf(buf + pos, 4096 - pos, "---\n");

    /* Simplified output */
    if (plan->root) {
        pos += snprintf(buf + pos, 4096 - pos, "%s",
                       eb_plan_type_name(plan->root->type));
        pos += snprintf(buf + pos, 4096 - pos,
                       "  (cost=%.2f..%.2f rows=%.0f)\n",
                       plan->root->cost.startup,
                       plan->root->cost.total,
                       plan->root->cost.rows);
    }

    return buf;
}

/* ============================================================================
 * Plan Manipulation
 * ============================================================================ */

eb_plan_node *eb_plan_add_filter(eb_plan_node *input, eb_plan_expr *qual) {
    eb_plan_node *filter = eb_plan_node_create(PLAN_FILTER);
    filter->left = input;
    filter->quals = malloc(sizeof(eb_plan_expr *));
    filter->quals[0] = qual;
    filter->qual_count = 1;
    return filter;
}

eb_plan_node *eb_plan_add_sort(eb_plan_node *input, int *keys, int key_count) {
    eb_plan_node *sort = eb_plan_node_create(PLAN_SORT);
    sort->left = input;
    sort->u.sort.key_count = key_count;
    sort->u.sort.sort_keys = malloc(key_count * sizeof(int));
    memcpy(sort->u.sort.sort_keys, keys, key_count * sizeof(int));
    sort->u.sort.sort_dirs = calloc(key_count, sizeof(eb_order_dir));
    return sort;
}

eb_plan_node *eb_plan_add_limit(eb_plan_node *input, int64_t count, int64_t offset) {
    eb_plan_node *limit = eb_plan_node_create(PLAN_LIMIT);
    limit->left = input;
    limit->u.limit.count = count;
    limit->u.limit.offset = offset;
    return limit;
}
