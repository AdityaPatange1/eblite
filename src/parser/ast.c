/*
 * EBLite - AST Implementation
 */

#include "ast.h"
#include "../core/memory.h"
#include <stdio.h>
#include <string.h>

/* ============================================================================
 * Node Creation/Destruction
 * ============================================================================ */

eb_ast_node *eb_ast_node_create(eb_ast_type type) {
    eb_ast_node *node = eb_calloc(1, sizeof(eb_ast_node));
    if (node) {
        node->type = type;
    }
    return node;
}

static void free_string(char *str) {
    if (str) eb_free(str);
}

void eb_ast_node_destroy(eb_ast_node *node) {
    if (!node) return;

    switch (node->type) {
    case AST_LITERAL_STRING:
    case AST_LITERAL_BLOB:
        free_string(node->u.str_val.str);
        break;

    case AST_COLUMN_REF:
        free_string(node->u.column_ref.table);
        free_string(node->u.column_ref.column);
        break;

    case AST_BINARY_OP:
        eb_ast_node_destroy(node->u.binary.left);
        eb_ast_node_destroy(node->u.binary.right);
        break;

    case AST_UNARY_OP:
        eb_ast_node_destroy(node->u.unary.operand);
        break;

    case AST_COMPARE:
        eb_ast_node_destroy(node->u.compare.left);
        eb_ast_node_destroy(node->u.compare.right);
        break;

    case AST_BETWEEN:
        eb_ast_node_destroy(node->u.between.expr);
        eb_ast_node_destroy(node->u.between.low);
        eb_ast_node_destroy(node->u.between.high);
        break;

    case AST_IN:
        eb_ast_node_destroy(node->u.in_expr.expr);
        eb_ast_list_destroy(node->u.in_expr.values);
        break;

    case AST_LIKE:
        eb_ast_node_destroy(node->u.like.expr);
        eb_ast_node_destroy(node->u.like.pattern);
        eb_ast_node_destroy(node->u.like.escape);
        break;

    case AST_IS_NULL:
        eb_ast_node_destroy(node->u.is_null.expr);
        break;

    case AST_AND:
    case AST_OR:
        eb_ast_node_destroy(node->u.logical.left);
        eb_ast_node_destroy(node->u.logical.right);
        break;

    case AST_NOT:
        eb_ast_node_destroy(node->u.not_expr.operand);
        break;

    case AST_FUNCTION_CALL:
    case AST_AGGREGATE:
        free_string(node->u.func.name);
        eb_ast_list_destroy(node->u.func.args);
        break;

    case AST_CAST:
        eb_ast_node_destroy(node->u.cast.expr);
        break;

    case AST_SELECT:
        eb_ast_list_destroy(node->u.select.columns);
        eb_ast_node_destroy(node->u.select.from);
        eb_ast_node_destroy(node->u.select.where);
        eb_ast_list_destroy(node->u.select.group_by);
        eb_ast_node_destroy(node->u.select.having);
        eb_ast_list_destroy(node->u.select.order_by);
        eb_ast_node_destroy(node->u.select.limit);
        eb_ast_node_destroy(node->u.select.offset);
        break;

    case AST_INSERT:
        free_string(node->u.insert.table);
        eb_ast_list_destroy(node->u.insert.columns);
        eb_ast_list_destroy(node->u.insert.values);
        eb_ast_node_destroy(node->u.insert.on_conflict);
        eb_ast_list_destroy(node->u.insert.returning);
        break;

    case AST_UPDATE:
        free_string(node->u.update.table);
        eb_ast_list_destroy(node->u.update.assignments);
        eb_ast_node_destroy(node->u.update.where);
        eb_ast_list_destroy(node->u.update.returning);
        break;

    case AST_DELETE:
        free_string(node->u.delete_stmt.table);
        eb_ast_node_destroy(node->u.delete_stmt.where);
        eb_ast_list_destroy(node->u.delete_stmt.returning);
        break;

    case AST_CREATE_TABLE:
        free_string(node->u.create_table.name);
        eb_ast_list_destroy(node->u.create_table.columns);
        eb_ast_list_destroy(node->u.create_table.constraints);
        break;

    case AST_DROP_TABLE:
        free_string(node->u.drop_table.name);
        break;

    case AST_CREATE_INDEX:
        free_string(node->u.create_index.name);
        free_string(node->u.create_index.table);
        eb_ast_list_destroy(node->u.create_index.columns);
        break;

    case AST_TABLE_REF:
        free_string(node->u.table_ref.name);
        free_string(node->u.table_ref.alias);
        eb_ast_node_destroy(node->u.table_ref.subquery);
        break;

    case AST_JOIN:
        eb_ast_node_destroy(node->u.join.left);
        eb_ast_node_destroy(node->u.join.right);
        eb_ast_node_destroy(node->u.join.condition);
        eb_ast_list_destroy(node->u.join.using_cols);
        break;

    case AST_ALIAS:
        eb_ast_node_destroy(node->u.alias.expr);
        free_string(node->u.alias.alias);
        break;

    case AST_COLUMN_DEF:
        free_string(node->u.column_def.name);
        eb_ast_list_destroy(node->u.column_def.constraints);
        break;

    case AST_CONSTRAINT:
        free_string(node->u.constraint.name);
        eb_ast_node_destroy(node->u.constraint.expr);
        free_string(node->u.constraint.ref_table);
        eb_ast_list_destroy(node->u.constraint.ref_columns);
        break;

    case AST_ASSIGNMENT:
        free_string(node->u.assignment.column);
        eb_ast_node_destroy(node->u.assignment.value);
        break;

    case AST_ORDER_BY:
        eb_ast_node_destroy(node->u.order_item.expr);
        break;

    case AST_CASE:
        eb_ast_node_destroy(node->u.case_expr.operand);
        eb_ast_list_destroy(node->u.case_expr.when_clauses);
        eb_ast_node_destroy(node->u.case_expr.else_clause);
        break;

    case AST_WHEN:
        eb_ast_node_destroy(node->u.when_clause.condition);
        eb_ast_node_destroy(node->u.when_clause.result);
        break;

    case AST_PARAMETER:
        free_string(node->u.param.name);
        break;

    default:
        break;
    }

    eb_free(node);
}

/* ============================================================================
 * List Operations
 * ============================================================================ */

eb_ast_list *eb_ast_list_create(void) {
    eb_ast_list *list = eb_calloc(1, sizeof(eb_ast_list));
    if (list) {
        list->capacity = 8;
        list->items = eb_calloc(list->capacity, sizeof(eb_ast_node *));
    }
    return list;
}

void eb_ast_list_destroy(eb_ast_list *list) {
    if (!list) return;

    for (size_t i = 0; i < list->count; i++) {
        eb_ast_node_destroy(list->items[i]);
    }
    eb_free(list->items);
    eb_free(list);
}

void eb_ast_list_append(eb_ast_list *list, eb_ast_node *node) {
    if (!list) return;

    if (list->count >= list->capacity) {
        list->capacity *= 2;
        list->items = eb_realloc(list->items,
                                  list->capacity * sizeof(eb_ast_node *));
    }

    list->items[list->count++] = node;
}

eb_ast_node *eb_ast_list_get(eb_ast_list *list, size_t index) {
    if (!list || index >= list->count) return NULL;
    return list->items[index];
}

/* ============================================================================
 * Literal Nodes
 * ============================================================================ */

eb_ast_node *eb_ast_int(int64_t value) {
    eb_ast_node *node = eb_ast_node_create(AST_LITERAL_INT);
    if (node) {
        node->u.int_val = value;
    }
    return node;
}

eb_ast_node *eb_ast_float(double value) {
    eb_ast_node *node = eb_ast_node_create(AST_LITERAL_FLOAT);
    if (node) {
        node->u.float_val = value;
    }
    return node;
}

eb_ast_node *eb_ast_string(const char *str, size_t len) {
    eb_ast_node *node = eb_ast_node_create(AST_LITERAL_STRING);
    if (node) {
        node->u.str_val.str = eb_strndup(str, len);
        node->u.str_val.len = len;
    }
    return node;
}

eb_ast_node *eb_ast_blob(const void *data, size_t len) {
    eb_ast_node *node = eb_ast_node_create(AST_LITERAL_BLOB);
    if (node) {
        node->u.str_val.str = eb_memdup(data, len);
        node->u.str_val.len = len;
    }
    return node;
}

eb_ast_node *eb_ast_null(void) {
    return eb_ast_node_create(AST_LITERAL_NULL);
}

eb_ast_node *eb_ast_bool(bool value) {
    eb_ast_node *node = eb_ast_node_create(AST_LITERAL_BOOL);
    if (node) {
        node->u.bool_val = value;
    }
    return node;
}

/* ============================================================================
 * Expression Nodes
 * ============================================================================ */

eb_ast_node *eb_ast_column_ref(const char *table, const char *column) {
    eb_ast_node *node = eb_ast_node_create(AST_COLUMN_REF);
    if (node) {
        node->u.column_ref.table = table ? eb_strdup(table) : NULL;
        node->u.column_ref.column = column ? eb_strdup(column) : NULL;
    }
    return node;
}

eb_ast_node *eb_ast_binary(eb_binary_op op, eb_ast_node *left, eb_ast_node *right) {
    eb_ast_node *node = eb_ast_node_create(AST_BINARY_OP);
    if (node) {
        node->u.binary.op = op;
        node->u.binary.left = left;
        node->u.binary.right = right;
    }
    return node;
}

eb_ast_node *eb_ast_unary(eb_unary_op op, eb_ast_node *operand) {
    eb_ast_node *node = eb_ast_node_create(AST_UNARY_OP);
    if (node) {
        node->u.unary.op = op;
        node->u.unary.operand = operand;
    }
    return node;
}

eb_ast_node *eb_ast_compare(eb_compare_op op, eb_ast_node *left, eb_ast_node *right) {
    eb_ast_node *node = eb_ast_node_create(AST_COMPARE);
    if (node) {
        node->u.compare.op = op;
        node->u.compare.left = left;
        node->u.compare.right = right;
    }
    return node;
}

eb_ast_node *eb_ast_function(const char *name, eb_ast_list *args) {
    eb_ast_node *node = eb_ast_node_create(AST_FUNCTION_CALL);
    if (node) {
        node->u.func.name = eb_strdup(name);
        node->u.func.args = args;
    }
    return node;
}

/* ============================================================================
 * Statement Nodes
 * ============================================================================ */

eb_ast_node *eb_ast_select(eb_ast_list *columns, eb_ast_node *from) {
    eb_ast_node *node = eb_ast_node_create(AST_SELECT);
    if (node) {
        node->u.select.columns = columns;
        node->u.select.from = from;
    }
    return node;
}

eb_ast_node *eb_ast_insert(const char *table, eb_ast_list *columns, eb_ast_list *values) {
    eb_ast_node *node = eb_ast_node_create(AST_INSERT);
    if (node) {
        node->u.insert.table = eb_strdup(table);
        node->u.insert.columns = columns;
        node->u.insert.values = values;
    }
    return node;
}

eb_ast_node *eb_ast_update(const char *table, eb_ast_list *assignments, eb_ast_node *where) {
    eb_ast_node *node = eb_ast_node_create(AST_UPDATE);
    if (node) {
        node->u.update.table = eb_strdup(table);
        node->u.update.assignments = assignments;
        node->u.update.where = where;
    }
    return node;
}

eb_ast_node *eb_ast_delete(const char *table, eb_ast_node *where) {
    eb_ast_node *node = eb_ast_node_create(AST_DELETE);
    if (node) {
        node->u.delete_stmt.table = eb_strdup(table);
        node->u.delete_stmt.where = where;
    }
    return node;
}

/* ============================================================================
 * Debug
 * ============================================================================ */

static const char *ast_type_names[] = {
    [AST_SELECT] = "SELECT",
    [AST_INSERT] = "INSERT",
    [AST_UPDATE] = "UPDATE",
    [AST_DELETE] = "DELETE",
    [AST_CREATE_TABLE] = "CREATE_TABLE",
    [AST_DROP_TABLE] = "DROP_TABLE",
    [AST_CREATE_INDEX] = "CREATE_INDEX",
    [AST_DROP_INDEX] = "DROP_INDEX",
    [AST_BEGIN] = "BEGIN",
    [AST_COMMIT] = "COMMIT",
    [AST_ROLLBACK] = "ROLLBACK",
    [AST_LITERAL_INT] = "INT",
    [AST_LITERAL_FLOAT] = "FLOAT",
    [AST_LITERAL_STRING] = "STRING",
    [AST_LITERAL_BLOB] = "BLOB",
    [AST_LITERAL_NULL] = "NULL",
    [AST_LITERAL_BOOL] = "BOOL",
    [AST_COLUMN_REF] = "COLUMN_REF",
    [AST_STAR] = "STAR",
    [AST_PARAMETER] = "PARAMETER",
    [AST_BINARY_OP] = "BINARY_OP",
    [AST_UNARY_OP] = "UNARY_OP",
    [AST_COMPARE] = "COMPARE",
    [AST_BETWEEN] = "BETWEEN",
    [AST_IN] = "IN",
    [AST_LIKE] = "LIKE",
    [AST_IS_NULL] = "IS_NULL",
    [AST_AND] = "AND",
    [AST_OR] = "OR",
    [AST_NOT] = "NOT",
    [AST_FUNCTION_CALL] = "FUNCTION",
    [AST_AGGREGATE] = "AGGREGATE",
    [AST_CAST] = "CAST",
    [AST_FROM_CLAUSE] = "FROM",
    [AST_JOIN] = "JOIN",
    [AST_WHERE_CLAUSE] = "WHERE",
    [AST_GROUP_BY] = "GROUP_BY",
    [AST_HAVING] = "HAVING",
    [AST_ORDER_BY] = "ORDER_BY",
    [AST_LIMIT] = "LIMIT",
    [AST_OFFSET] = "OFFSET",
    [AST_TABLE_REF] = "TABLE_REF",
    [AST_SUBQUERY] = "SUBQUERY",
    [AST_ALIAS] = "ALIAS",
    [AST_COLUMN_DEF] = "COLUMN_DEF",
    [AST_TYPE_NAME] = "TYPE_NAME",
    [AST_CONSTRAINT] = "CONSTRAINT",
    [AST_ASSIGNMENT] = "ASSIGNMENT",
    [AST_VALUE_LIST] = "VALUE_LIST",
    [AST_COLUMN_LIST] = "COLUMN_LIST",
    [AST_CASE] = "CASE",
    [AST_WHEN] = "WHEN",
};

const char *eb_ast_type_name(eb_ast_type type) {
    if (type < sizeof(ast_type_names) / sizeof(ast_type_names[0])) {
        return ast_type_names[type] ? ast_type_names[type] : "UNKNOWN";
    }
    return "UNKNOWN";
}

void eb_ast_print(eb_ast_node *node, int indent) {
    if (!node) return;

    for (int i = 0; i < indent; i++) printf("  ");

    printf("%s", eb_ast_type_name(node->type));

    switch (node->type) {
    case AST_LITERAL_INT:
        printf(": %lld", (long long)node->u.int_val);
        break;
    case AST_LITERAL_FLOAT:
        printf(": %g", node->u.float_val);
        break;
    case AST_LITERAL_STRING:
        printf(": '%s'", node->u.str_val.str);
        break;
    case AST_LITERAL_BOOL:
        printf(": %s", node->u.bool_val ? "TRUE" : "FALSE");
        break;
    case AST_COLUMN_REF:
        if (node->u.column_ref.table) {
            printf(": %s.%s", node->u.column_ref.table, node->u.column_ref.column);
        } else {
            printf(": %s", node->u.column_ref.column);
        }
        break;
    case AST_FUNCTION_CALL:
    case AST_AGGREGATE:
        printf(": %s", node->u.func.name);
        break;
    case AST_TABLE_REF:
        printf(": %s", node->u.table_ref.name);
        if (node->u.table_ref.alias) {
            printf(" AS %s", node->u.table_ref.alias);
        }
        break;
    default:
        break;
    }

    printf("\n");

    /* Recursively print children */
    switch (node->type) {
    case AST_BINARY_OP:
        eb_ast_print(node->u.binary.left, indent + 1);
        eb_ast_print(node->u.binary.right, indent + 1);
        break;
    case AST_UNARY_OP:
        eb_ast_print(node->u.unary.operand, indent + 1);
        break;
    case AST_COMPARE:
        eb_ast_print(node->u.compare.left, indent + 1);
        eb_ast_print(node->u.compare.right, indent + 1);
        break;
    case AST_SELECT:
        if (node->u.select.columns) {
            for (int i = 0; i < indent + 1; i++) printf("  ");
            printf("COLUMNS:\n");
            for (size_t i = 0; i < node->u.select.columns->count; i++) {
                eb_ast_print(node->u.select.columns->items[i], indent + 2);
            }
        }
        eb_ast_print(node->u.select.from, indent + 1);
        eb_ast_print(node->u.select.where, indent + 1);
        break;
    case AST_FUNCTION_CALL:
    case AST_AGGREGATE:
        if (node->u.func.args) {
            for (size_t i = 0; i < node->u.func.args->count; i++) {
                eb_ast_print(node->u.func.args->items[i], indent + 1);
            }
        }
        break;
    default:
        break;
    }
}
