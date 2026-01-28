/*
 * EBLite - SQL Parser
 *
 * Recursive descent parser for SQL statements.
 * Supports SELECT, INSERT, UPDATE, DELETE, CREATE, DROP, and transactions.
 */

#ifndef EBLITE_PARSER_PARSER_H
#define EBLITE_PARSER_PARSER_H

#include "lexer.h"
#include "ast.h"

/* Parser error codes */
typedef enum eb_parse_error {
    PARSE_OK = 0,
    PARSE_ERROR_UNEXPECTED_TOKEN,
    PARSE_ERROR_EXPECTED_TOKEN,
    PARSE_ERROR_INVALID_SYNTAX,
    PARSE_ERROR_UNTERMINATED_STRING,
    PARSE_ERROR_INVALID_NUMBER,
    PARSE_ERROR_NESTED_TOO_DEEP,
    PARSE_ERROR_OUT_OF_MEMORY,
    PARSE_ERROR_INVALID_EXPRESSION,
    PARSE_ERROR_INVALID_STATEMENT,
    PARSE_ERROR_DUPLICATE_COLUMN,
    PARSE_ERROR_MISSING_TABLE,
    PARSE_ERROR_MISSING_COLUMN,
    PARSE_ERROR_INVALID_JOIN,
    PARSE_ERROR_INVALID_ORDER,
    PARSE_ERROR_INVALID_GROUP,
    PARSE_ERROR_INVALID_CONSTRAINT,
} eb_parse_error;

/* Parser configuration */
typedef struct eb_parser_config {
    int max_depth;              /* Maximum nesting depth (default: 100) */
    int max_columns;            /* Maximum columns in SELECT (default: 1000) */
    int max_values;             /* Maximum VALUES rows (default: 10000) */
    bool allow_subqueries;      /* Allow subqueries (default: true) */
    bool allow_joins;           /* Allow JOIN syntax (default: true) */
    bool allow_unions;          /* Allow UNION/INTERSECT/EXCEPT (default: true) */
    bool strict_mode;           /* Strict SQL parsing (default: false) */
} eb_parser_config;

/* Parser state */
typedef struct eb_parser {
    eb_lexer lexer;             /* Tokenizer */
    eb_token current;           /* Current token */
    eb_token previous;          /* Previous token */

    /* Configuration */
    eb_parser_config config;

    /* State */
    int depth;                  /* Current nesting depth */
    int param_count;            /* Parameter counter for ? params */

    /* Error handling */
    eb_parse_error error;
    char error_msg[512];
    eb_token_pos error_pos;
    bool panic_mode;            /* Error recovery mode */

    /* Memory pool for AST nodes */
    void *arena;                /* Arena allocator (optional) */
} eb_parser;

/* ============================================================================
 * Parser API
 * ============================================================================ */

/* Initialize parser with SQL string */
void eb_parser_init(eb_parser *parser, const char *sql, size_t len);

/* Initialize with custom configuration */
void eb_parser_init_config(eb_parser *parser, const char *sql, size_t len,
                           const eb_parser_config *config);

/* Set arena allocator for AST nodes */
void eb_parser_set_arena(eb_parser *parser, void *arena);

/* Parse complete SQL statement */
eb_ast_node *eb_parser_parse(eb_parser *parser);

/* Parse multiple statements (separated by ;) */
eb_ast_list *eb_parser_parse_multi(eb_parser *parser);

/* Check if parsing succeeded */
bool eb_parser_ok(eb_parser *parser);

/* Get error information */
eb_parse_error eb_parser_error(eb_parser *parser);
const char *eb_parser_error_msg(eb_parser *parser);
eb_token_pos eb_parser_error_pos(eb_parser *parser);

/* Format error message with source context */
char *eb_parser_format_error(eb_parser *parser, const char *source);

/* Get human-readable error name */
const char *eb_parse_error_name(eb_parse_error error);

/* Default configuration */
eb_parser_config eb_parser_default_config(void);

/* ============================================================================
 * Statement Parsing (exposed for testing)
 * ============================================================================ */

/* Parse individual statement types */
eb_ast_node *eb_parse_select(eb_parser *parser);
eb_ast_node *eb_parse_insert(eb_parser *parser);
eb_ast_node *eb_parse_update(eb_parser *parser);
eb_ast_node *eb_parse_delete(eb_parser *parser);
eb_ast_node *eb_parse_create_table(eb_parser *parser);
eb_ast_node *eb_parse_drop_table(eb_parser *parser);
eb_ast_node *eb_parse_create_index(eb_parser *parser);
eb_ast_node *eb_parse_drop_index(eb_parser *parser);

/* Parse expressions */
eb_ast_node *eb_parse_expression(eb_parser *parser);
eb_ast_node *eb_parse_or_expr(eb_parser *parser);
eb_ast_node *eb_parse_and_expr(eb_parser *parser);
eb_ast_node *eb_parse_not_expr(eb_parser *parser);
eb_ast_node *eb_parse_comparison(eb_parser *parser);
eb_ast_node *eb_parse_addition(eb_parser *parser);
eb_ast_node *eb_parse_multiplication(eb_parser *parser);
eb_ast_node *eb_parse_unary(eb_parser *parser);
eb_ast_node *eb_parse_primary(eb_parser *parser);

/* Parse clauses */
eb_ast_node *eb_parse_from_clause(eb_parser *parser);
eb_ast_node *eb_parse_where_clause(eb_parser *parser);
eb_ast_list *eb_parse_group_by(eb_parser *parser);
eb_ast_node *eb_parse_having_clause(eb_parser *parser);
eb_ast_list *eb_parse_order_by(eb_parser *parser);
eb_ast_node *eb_parse_limit_clause(eb_parser *parser);

/* Parse column/table references */
eb_ast_node *eb_parse_column_ref(eb_parser *parser);
eb_ast_node *eb_parse_table_ref(eb_parser *parser);
eb_ast_list *eb_parse_column_list(eb_parser *parser);
eb_ast_list *eb_parse_value_list(eb_parser *parser);

#endif /* EBLITE_PARSER_PARSER_H */
