/*
 * EBLite - Abstract Syntax Tree
 *
 * AST node definitions for SQL statements.
 */

#ifndef EBLITE_PARSER_AST_H
#define EBLITE_PARSER_AST_H

#include "lexer.h"
#include <stdint.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct eb_ast_node eb_ast_node;
typedef struct eb_ast_list eb_ast_list;

/* AST node types */
typedef enum eb_ast_type {
    /* Statements */
    AST_SELECT,
    AST_INSERT,
    AST_UPDATE,
    AST_DELETE,
    AST_CREATE_TABLE,
    AST_DROP_TABLE,
    AST_CREATE_INDEX,
    AST_DROP_INDEX,
    AST_BEGIN,
    AST_COMMIT,
    AST_ROLLBACK,

    /* Expressions */
    AST_LITERAL_INT,
    AST_LITERAL_FLOAT,
    AST_LITERAL_STRING,
    AST_LITERAL_BLOB,
    AST_LITERAL_NULL,
    AST_LITERAL_BOOL,
    AST_COLUMN_REF,
    AST_STAR,
    AST_PARAMETER,

    /* Binary operations */
    AST_BINARY_OP,
    AST_UNARY_OP,

    /* Comparisons */
    AST_COMPARE,
    AST_BETWEEN,
    AST_IN,
    AST_LIKE,
    AST_IS_NULL,

    /* Boolean */
    AST_AND,
    AST_OR,
    AST_NOT,

    /* Functions */
    AST_FUNCTION_CALL,
    AST_AGGREGATE,
    AST_CAST,

    /* Clauses */
    AST_FROM_CLAUSE,
    AST_JOIN,
    AST_WHERE_CLAUSE,
    AST_GROUP_BY,
    AST_HAVING,
    AST_ORDER_BY,
    AST_LIMIT,
    AST_OFFSET,

    /* Table references */
    AST_TABLE_REF,
    AST_SUBQUERY,
    AST_ALIAS,

    /* Column definitions */
    AST_COLUMN_DEF,
    AST_TYPE_NAME,
    AST_CONSTRAINT,

    /* Other */
    AST_ASSIGNMENT,
    AST_VALUE_LIST,
    AST_COLUMN_LIST,
    AST_CASE,
    AST_WHEN,
} eb_ast_type;

/* Binary operator types */
typedef enum eb_binary_op {
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
    OP_CONCAT,
    OP_BITAND,
    OP_BITOR,
    OP_LSHIFT,
    OP_RSHIFT,
    OP_JSON_ARROW,
    OP_JSON_ARROW2,
} eb_binary_op;

/* Comparison operator types */
typedef enum eb_compare_op {
    CMP_EQ,
    CMP_NE,
    CMP_LT,
    CMP_LE,
    CMP_GT,
    CMP_GE,
} eb_compare_op;

/* Unary operator types */
typedef enum eb_unary_op {
    UNARY_MINUS,
    UNARY_PLUS,
    UNARY_NOT,
    UNARY_BITNOT,
} eb_unary_op;

/* Join types */
typedef enum eb_join_type {
    JOIN_INNER,
    JOIN_LEFT,
    JOIN_RIGHT,
    JOIN_FULL,
    JOIN_CROSS,
} eb_join_type;

/* Order direction */
typedef enum eb_order_dir {
    ORDER_ASC,
    ORDER_DESC,
} eb_order_dir;

/* Nulls ordering */
typedef enum eb_nulls_order {
    NULLS_DEFAULT,
    NULLS_FIRST,
    NULLS_LAST,
} eb_nulls_order;

/* Data types */
typedef enum eb_data_type {
    TYPE_INTEGER,
    TYPE_BIGINT,
    TYPE_SMALLINT,
    TYPE_REAL,
    TYPE_DOUBLE,
    TYPE_DECIMAL,
    TYPE_TEXT,
    TYPE_VARCHAR,
    TYPE_CHAR,
    TYPE_BLOB,
    TYPE_BOOLEAN,
    TYPE_DATE,
    TYPE_TIME,
    TYPE_TIMESTAMP,
    TYPE_DATETIME,
    TYPE_JSON,
} eb_data_type;

/* Constraint types */
typedef enum eb_constraint_type {
    CONSTRAINT_PRIMARY_KEY,
    CONSTRAINT_UNIQUE,
    CONSTRAINT_NOT_NULL,
    CONSTRAINT_CHECK,
    CONSTRAINT_DEFAULT,
    CONSTRAINT_FOREIGN_KEY,
} eb_constraint_type;

/* ============================================================================
 * AST Node Structures
 * ============================================================================ */

/* Node list */
struct eb_ast_list {
    eb_ast_node **items;
    size_t count;
    size_t capacity;
};

/* Base node */
struct eb_ast_node {
    eb_ast_type type;
    eb_token_pos pos;

    union {
        /* Literals */
        int64_t int_val;
        double float_val;
        bool bool_val;
        struct {
            char *str;
            size_t len;
        } str_val;

        /* Column reference */
        struct {
            char *table;
            char *column;
        } column_ref;

        /* Binary operation */
        struct {
            eb_binary_op op;
            eb_ast_node *left;
            eb_ast_node *right;
        } binary;

        /* Unary operation */
        struct {
            eb_unary_op op;
            eb_ast_node *operand;
        } unary;

        /* Comparison */
        struct {
            eb_compare_op op;
            eb_ast_node *left;
            eb_ast_node *right;
        } compare;

        /* BETWEEN */
        struct {
            eb_ast_node *expr;
            eb_ast_node *low;
            eb_ast_node *high;
            bool negated;
        } between;

        /* IN */
        struct {
            eb_ast_node *expr;
            eb_ast_list *values;    /* or subquery */
            bool negated;
        } in_expr;

        /* LIKE */
        struct {
            eb_ast_node *expr;
            eb_ast_node *pattern;
            eb_ast_node *escape;
            bool negated;
            bool icase;             /* ILIKE */
        } like;

        /* IS NULL */
        struct {
            eb_ast_node *expr;
            bool negated;
        } is_null;

        /* AND/OR */
        struct {
            eb_ast_node *left;
            eb_ast_node *right;
        } logical;

        /* NOT */
        struct {
            eb_ast_node *operand;
        } not_expr;

        /* Function call */
        struct {
            char *name;
            eb_ast_list *args;
            bool distinct;          /* For aggregates */
        } func;

        /* CAST */
        struct {
            eb_ast_node *expr;
            eb_data_type target_type;
            int precision;
            int scale;
        } cast;

        /* SELECT statement */
        struct {
            eb_ast_list *columns;   /* Result columns */
            eb_ast_node *from;      /* FROM clause */
            eb_ast_node *where;     /* WHERE clause */
            eb_ast_list *group_by;  /* GROUP BY */
            eb_ast_node *having;    /* HAVING */
            eb_ast_list *order_by;  /* ORDER BY */
            eb_ast_node *limit;     /* LIMIT */
            eb_ast_node *offset;    /* OFFSET */
            bool distinct;
            bool all;
        } select;

        /* INSERT statement */
        struct {
            char *table;
            eb_ast_list *columns;   /* Column list (optional) */
            eb_ast_list *values;    /* VALUES or subquery */
            eb_ast_node *on_conflict;
            eb_ast_list *returning;
        } insert;

        /* UPDATE statement */
        struct {
            char *table;
            eb_ast_list *assignments;
            eb_ast_node *where;
            eb_ast_list *returning;
        } update;

        /* DELETE statement */
        struct {
            char *table;
            eb_ast_node *where;
            eb_ast_list *returning;
        } delete_stmt;

        /* CREATE TABLE */
        struct {
            char *name;
            eb_ast_list *columns;
            eb_ast_list *constraints;
            bool if_not_exists;
        } create_table;

        /* DROP TABLE */
        struct {
            char *name;
            bool if_exists;
            bool cascade;
        } drop_table;

        /* CREATE INDEX */
        struct {
            char *name;
            char *table;
            eb_ast_list *columns;
            bool unique;
            bool if_not_exists;
        } create_index;

        /* Table reference */
        struct {
            char *name;
            char *alias;
            eb_ast_node *subquery;
        } table_ref;

        /* JOIN */
        struct {
            eb_join_type join_type;
            eb_ast_node *left;
            eb_ast_node *right;
            eb_ast_node *condition;
            eb_ast_list *using_cols;
        } join;

        /* Alias */
        struct {
            eb_ast_node *expr;
            char *alias;
        } alias;

        /* Column definition */
        struct {
            char *name;
            eb_data_type data_type;
            int precision;
            int scale;
            eb_ast_list *constraints;
        } column_def;

        /* Constraint */
        struct {
            eb_constraint_type constraint_type;
            char *name;
            eb_ast_node *expr;          /* For CHECK */
            char *ref_table;            /* For FOREIGN KEY */
            eb_ast_list *ref_columns;
        } constraint;

        /* Assignment */
        struct {
            char *column;
            eb_ast_node *value;
        } assignment;

        /* ORDER BY item */
        struct {
            eb_ast_node *expr;
            eb_order_dir direction;
            eb_nulls_order nulls;
        } order_item;

        /* CASE */
        struct {
            eb_ast_node *operand;   /* NULL for searched CASE */
            eb_ast_list *when_clauses;
            eb_ast_node *else_clause;
        } case_expr;

        /* WHEN */
        struct {
            eb_ast_node *condition;
            eb_ast_node *result;
        } when_clause;

        /* Parameter */
        struct {
            int index;              /* 0 for ?, 1+ for $N */
            char *name;             /* For :name */
        } param;
    } u;
};

/* ============================================================================
 * AST API
 * ============================================================================ */

/* Node creation */
eb_ast_node *eb_ast_node_create(eb_ast_type type);
void eb_ast_node_destroy(eb_ast_node *node);

/* List operations */
eb_ast_list *eb_ast_list_create(void);
void eb_ast_list_destroy(eb_ast_list *list);
void eb_ast_list_append(eb_ast_list *list, eb_ast_node *node);
eb_ast_node *eb_ast_list_get(eb_ast_list *list, size_t index);

/* Literal nodes */
eb_ast_node *eb_ast_int(int64_t value);
eb_ast_node *eb_ast_float(double value);
eb_ast_node *eb_ast_string(const char *str, size_t len);
eb_ast_node *eb_ast_blob(const void *data, size_t len);
eb_ast_node *eb_ast_null(void);
eb_ast_node *eb_ast_bool(bool value);

/* Expression nodes */
eb_ast_node *eb_ast_column_ref(const char *table, const char *column);
eb_ast_node *eb_ast_binary(eb_binary_op op, eb_ast_node *left, eb_ast_node *right);
eb_ast_node *eb_ast_unary(eb_unary_op op, eb_ast_node *operand);
eb_ast_node *eb_ast_compare(eb_compare_op op, eb_ast_node *left, eb_ast_node *right);
eb_ast_node *eb_ast_function(const char *name, eb_ast_list *args);

/* Statement nodes */
eb_ast_node *eb_ast_select(eb_ast_list *columns, eb_ast_node *from);
eb_ast_node *eb_ast_insert(const char *table, eb_ast_list *columns, eb_ast_list *values);
eb_ast_node *eb_ast_update(const char *table, eb_ast_list *assignments, eb_ast_node *where);
eb_ast_node *eb_ast_delete(const char *table, eb_ast_node *where);

/* Debug */
void eb_ast_print(eb_ast_node *node, int indent);
const char *eb_ast_type_name(eb_ast_type type);

#endif /* EBLITE_PARSER_AST_H */
