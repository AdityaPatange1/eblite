/*
 * EBLite - SQL Parser Implementation
 *
 * Recursive descent parser with Pratt parsing for expressions.
 */

#include "parser.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

/* ============================================================================
 * Internal Helpers
 * ============================================================================ */

/* Advance to next token */
static void advance(eb_parser *parser) {
    parser->previous = parser->current;
    parser->current = eb_lexer_next(&parser->lexer);

    if (parser->current.type == TOK_ERROR) {
        parser->error = PARSE_ERROR_INVALID_SYNTAX;
        snprintf(parser->error_msg, sizeof(parser->error_msg),
                 "%s", parser->lexer.error_msg);
        parser->error_pos = parser->current.start;
        parser->panic_mode = true;
    }
}

/* Check if current token matches type */
static bool check(eb_parser *parser, eb_token_type type) {
    return parser->current.type == type;
}

/* Match and consume token if it matches */
static bool match(eb_parser *parser, eb_token_type type) {
    if (!check(parser, type)) return false;
    advance(parser);
    return true;
}

/* Report error at current token */
static void error_at(eb_parser *parser, eb_token *token, const char *fmt, ...) {
    if (parser->panic_mode) return;
    parser->panic_mode = true;

    parser->error = PARSE_ERROR_INVALID_SYNTAX;
    parser->error_pos = token->start;

    va_list args;
    va_start(args, fmt);
    vsnprintf(parser->error_msg, sizeof(parser->error_msg), fmt, args);
    va_end(args);
}

/* Report error at current position */
static void error(eb_parser *parser, const char *fmt, ...) {
    if (parser->panic_mode) return;
    parser->panic_mode = true;

    parser->error = PARSE_ERROR_INVALID_SYNTAX;
    parser->error_pos = parser->current.start;

    va_list args;
    va_start(args, fmt);
    vsnprintf(parser->error_msg, sizeof(parser->error_msg), fmt, args);
    va_end(args);
}

/* Expect specific token, error if not found */
static bool expect(eb_parser *parser, eb_token_type type, const char *msg) {
    if (check(parser, type)) {
        advance(parser);
        return true;
    }
    error(parser, "Expected %s, got '%s'", msg, eb_token_type_name(parser->current.type));
    parser->error = PARSE_ERROR_EXPECTED_TOKEN;
    return false;
}

/* Synchronize after error */
static void synchronize(eb_parser *parser) {
    parser->panic_mode = false;

    while (parser->current.type != TOK_EOF) {
        if (parser->previous.type == TOK_SEMICOLON) return;

        switch (parser->current.type) {
            case TOK_SELECT:
            case TOK_INSERT:
            case TOK_UPDATE:
            case TOK_DELETE:
            case TOK_CREATE:
            case TOK_DROP:
            case TOK_ALTER:
            case TOK_BEGIN:
            case TOK_COMMIT:
            case TOK_ROLLBACK:
                return;
            default:
                break;
        }
        advance(parser);
    }
}

/* Duplicate string */
static char *str_dup(const char *s, size_t len) {
    char *dup = malloc(len + 1);
    if (dup) {
        memcpy(dup, s, len);
        dup[len] = '\0';
    }
    return dup;
}

/* ============================================================================
 * Expression Parsing (Pratt Parser)
 * ============================================================================ */

/* Operator precedence levels */
typedef enum {
    PREC_NONE,
    PREC_OR,            /* OR */
    PREC_AND,           /* AND */
    PREC_NOT,           /* NOT */
    PREC_COMPARE,       /* = <> < <= > >= IS LIKE IN BETWEEN */
    PREC_BITWISE,       /* | & ^ */
    PREC_SHIFT,         /* << >> */
    PREC_CONCAT,        /* || */
    PREC_TERM,          /* + - */
    PREC_FACTOR,        /* * / % */
    PREC_UNARY,         /* - + ~ NOT */
    PREC_CALL,          /* . () [] */
    PREC_PRIMARY
} Precedence;

/* Parse primary expression */
eb_ast_node *eb_parse_primary(eb_parser *parser) {
    eb_ast_node *node = NULL;

    switch (parser->current.type) {
        case TOK_INTEGER:
            node = eb_ast_int(parser->current.value.int_val);
            advance(parser);
            break;

        case TOK_FLOAT:
            node = eb_ast_float(parser->current.value.float_val);
            advance(parser);
            break;

        case TOK_STRING:
            node = eb_ast_string(parser->current.value.str_val.str,
                                parser->current.value.str_val.len);
            advance(parser);
            break;

        case TOK_NULL:
            node = eb_ast_null();
            advance(parser);
            break;

        case TOK_TRUE:
            node = eb_ast_bool(true);
            advance(parser);
            break;

        case TOK_FALSE:
            node = eb_ast_bool(false);
            advance(parser);
            break;

        case TOK_IDENTIFIER:
        case TOK_QUOTED_ID: {
            /* Could be column reference or function call */
            char *name = str_dup(parser->current.value.str_val.str,
                                parser->current.value.str_val.len);
            advance(parser);

            if (check(parser, TOK_DOT)) {
                /* Table.column reference */
                advance(parser);
                if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID) &&
                    !check(parser, TOK_STAR)) {
                    error(parser, "Expected column name after '.'");
                    free(name);
                    return NULL;
                }

                if (check(parser, TOK_STAR)) {
                    /* table.* */
                    node = eb_ast_node_create(AST_COLUMN_REF);
                    node->u.column_ref.table = name;
                    node->u.column_ref.column = str_dup("*", 1);
                    advance(parser);
                } else {
                    char *col = str_dup(parser->current.value.str_val.str,
                                       parser->current.value.str_val.len);
                    advance(parser);
                    node = eb_ast_column_ref(name, col);
                    free(name);
                    free(col);
                }
            } else if (check(parser, TOK_LPAREN)) {
                /* Function call */
                advance(parser);
                eb_ast_list *args = eb_ast_list_create();
                bool distinct = false;

                /* Check for DISTINCT in aggregate */
                if (match(parser, TOK_DISTINCT)) {
                    distinct = true;
                }

                if (!check(parser, TOK_RPAREN)) {
                    /* Handle special case COUNT(*) */
                    if (check(parser, TOK_STAR)) {
                        eb_ast_node *star = eb_ast_node_create(AST_STAR);
                        eb_ast_list_append(args, star);
                        advance(parser);
                    } else {
                        do {
                            eb_ast_node *arg = eb_parse_expression(parser);
                            if (!arg) {
                                eb_ast_list_destroy(args);
                                free(name);
                                return NULL;
                            }
                            eb_ast_list_append(args, arg);
                        } while (match(parser, TOK_COMMA));
                    }
                }

                if (!expect(parser, TOK_RPAREN, "')'")) {
                    eb_ast_list_destroy(args);
                    free(name);
                    return NULL;
                }

                node = eb_ast_function(name, args);
                node->u.func.distinct = distinct;
                free(name);
            } else {
                /* Simple column reference */
                node = eb_ast_column_ref(NULL, name);
                free(name);
            }
            break;
        }

        case TOK_STAR:
            node = eb_ast_node_create(AST_STAR);
            advance(parser);
            break;

        case TOK_PARAMETER: {
            node = eb_ast_node_create(AST_PARAMETER);
            if (parser->current.value.str_val.str[0] == '?') {
                node->u.param.index = parser->param_count++;
                node->u.param.name = NULL;
            } else if (parser->current.value.str_val.str[0] == '$') {
                /* $N style parameter */
                node->u.param.index = atoi(parser->current.value.str_val.str + 1);
                node->u.param.name = NULL;
            } else {
                /* :name style parameter */
                node->u.param.index = -1;
                node->u.param.name = str_dup(parser->current.value.str_val.str + 1,
                                            parser->current.value.str_val.len - 1);
            }
            advance(parser);
            break;
        }

        case TOK_LPAREN: {
            advance(parser);
            parser->depth++;
            if (parser->depth > parser->config.max_depth) {
                error(parser, "Maximum nesting depth exceeded");
                parser->error = PARSE_ERROR_NESTED_TOO_DEEP;
                return NULL;
            }

            /* Check for subquery */
            if (check(parser, TOK_SELECT)) {
                if (!parser->config.allow_subqueries) {
                    error(parser, "Subqueries not allowed");
                    return NULL;
                }
                node = eb_parse_select(parser);
                if (node) {
                    eb_ast_node *subq = eb_ast_node_create(AST_SUBQUERY);
                    subq->u.table_ref.subquery = node;
                    node = subq;
                }
            } else {
                node = eb_parse_expression(parser);
            }

            parser->depth--;
            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            break;
        }

        case TOK_CASE: {
            advance(parser);
            node = eb_ast_node_create(AST_CASE);
            node->u.case_expr.when_clauses = eb_ast_list_create();

            /* Check for simple CASE expr WHEN */
            if (!check(parser, TOK_WHEN)) {
                node->u.case_expr.operand = eb_parse_expression(parser);
                if (!node->u.case_expr.operand) {
                    eb_ast_node_destroy(node);
                    return NULL;
                }
            }

            /* Parse WHEN clauses */
            while (match(parser, TOK_WHEN)) {
                eb_ast_node *when_node = eb_ast_node_create(AST_WHEN);
                when_node->u.when_clause.condition = eb_parse_expression(parser);
                if (!when_node->u.when_clause.condition) {
                    eb_ast_node_destroy(when_node);
                    eb_ast_node_destroy(node);
                    return NULL;
                }

                if (!expect(parser, TOK_THEN, "THEN")) {
                    eb_ast_node_destroy(when_node);
                    eb_ast_node_destroy(node);
                    return NULL;
                }

                when_node->u.when_clause.result = eb_parse_expression(parser);
                if (!when_node->u.when_clause.result) {
                    eb_ast_node_destroy(when_node);
                    eb_ast_node_destroy(node);
                    return NULL;
                }

                eb_ast_list_append(node->u.case_expr.when_clauses, when_node);
            }

            /* Optional ELSE */
            if (match(parser, TOK_ELSE)) {
                node->u.case_expr.else_clause = eb_parse_expression(parser);
            }

            if (!expect(parser, TOK_END, "END")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            break;
        }

        case TOK_CAST: {
            advance(parser);
            if (!expect(parser, TOK_LPAREN, "'('")) return NULL;

            node = eb_ast_node_create(AST_CAST);
            node->u.cast.expr = eb_parse_expression(parser);
            if (!node->u.cast.expr) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            if (!expect(parser, TOK_AS, "AS")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            /* Parse type name */
            switch (parser->current.type) {
                case TOK_INTEGER_TYPE: node->u.cast.target_type = TYPE_INTEGER; break;
                case TOK_BIGINT: node->u.cast.target_type = TYPE_BIGINT; break;
                case TOK_SMALLINT: node->u.cast.target_type = TYPE_SMALLINT; break;
                case TOK_REAL: node->u.cast.target_type = TYPE_REAL; break;
                case TOK_DOUBLE: node->u.cast.target_type = TYPE_DOUBLE; break;
                case TOK_DECIMAL:
                case TOK_NUMERIC: node->u.cast.target_type = TYPE_DECIMAL; break;
                case TOK_TEXT: node->u.cast.target_type = TYPE_TEXT; break;
                case TOK_VARCHAR: node->u.cast.target_type = TYPE_VARCHAR; break;
                case TOK_CHAR: node->u.cast.target_type = TYPE_CHAR; break;
                case TOK_BLOB_TYPE: node->u.cast.target_type = TYPE_BLOB; break;
                case TOK_BOOLEAN: node->u.cast.target_type = TYPE_BOOLEAN; break;
                case TOK_DATE: node->u.cast.target_type = TYPE_DATE; break;
                case TOK_TIME: node->u.cast.target_type = TYPE_TIME; break;
                case TOK_TIMESTAMP: node->u.cast.target_type = TYPE_TIMESTAMP; break;
                case TOK_DATETIME: node->u.cast.target_type = TYPE_DATETIME; break;
                case TOK_JSON: node->u.cast.target_type = TYPE_JSON; break;
                default:
                    error(parser, "Expected type name");
                    eb_ast_node_destroy(node);
                    return NULL;
            }
            advance(parser);

            /* Optional precision */
            if (match(parser, TOK_LPAREN)) {
                if (!check(parser, TOK_INTEGER)) {
                    error(parser, "Expected integer");
                    eb_ast_node_destroy(node);
                    return NULL;
                }
                node->u.cast.precision = (int)parser->current.value.int_val;
                advance(parser);

                if (match(parser, TOK_COMMA)) {
                    if (!check(parser, TOK_INTEGER)) {
                        error(parser, "Expected integer");
                        eb_ast_node_destroy(node);
                        return NULL;
                    }
                    node->u.cast.scale = (int)parser->current.value.int_val;
                    advance(parser);
                }

                if (!expect(parser, TOK_RPAREN, "')'")) {
                    eb_ast_node_destroy(node);
                    return NULL;
                }
            }

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            break;
        }

        default:
            error(parser, "Unexpected token '%s'", eb_token_type_name(parser->current.type));
            return NULL;
    }

    return node;
}

/* Parse unary expression */
eb_ast_node *eb_parse_unary(eb_parser *parser) {
    if (match(parser, TOK_MINUS)) {
        eb_ast_node *operand = eb_parse_unary(parser);
        if (!operand) return NULL;
        return eb_ast_unary(UNARY_MINUS, operand);
    }
    if (match(parser, TOK_PLUS)) {
        eb_ast_node *operand = eb_parse_unary(parser);
        if (!operand) return NULL;
        return eb_ast_unary(UNARY_PLUS, operand);
    }
    if (match(parser, TOK_BITNOT)) {
        eb_ast_node *operand = eb_parse_unary(parser);
        if (!operand) return NULL;
        return eb_ast_unary(UNARY_BITNOT, operand);
    }
    return eb_parse_primary(parser);
}

/* Parse multiplication/division */
eb_ast_node *eb_parse_multiplication(eb_parser *parser) {
    eb_ast_node *left = eb_parse_unary(parser);
    if (!left) return NULL;

    while (true) {
        eb_binary_op op;
        if (match(parser, TOK_STAR)) op = OP_MUL;
        else if (match(parser, TOK_SLASH)) op = OP_DIV;
        else if (match(parser, TOK_PERCENT)) op = OP_MOD;
        else break;

        eb_ast_node *right = eb_parse_unary(parser);
        if (!right) {
            eb_ast_node_destroy(left);
            return NULL;
        }
        left = eb_ast_binary(op, left, right);
    }

    return left;
}

/* Parse addition/subtraction */
eb_ast_node *eb_parse_addition(eb_parser *parser) {
    eb_ast_node *left = eb_parse_multiplication(parser);
    if (!left) return NULL;

    while (true) {
        eb_binary_op op;
        if (match(parser, TOK_PLUS)) op = OP_ADD;
        else if (match(parser, TOK_MINUS)) op = OP_SUB;
        else if (match(parser, TOK_CONCAT)) op = OP_CONCAT;
        else if (match(parser, TOK_ARROW)) op = OP_JSON_ARROW;
        else if (match(parser, TOK_ARROW2)) op = OP_JSON_ARROW2;
        else break;

        eb_ast_node *right = eb_parse_multiplication(parser);
        if (!right) {
            eb_ast_node_destroy(left);
            return NULL;
        }
        left = eb_ast_binary(op, left, right);
    }

    return left;
}

/* Parse comparison expressions */
eb_ast_node *eb_parse_comparison(eb_parser *parser) {
    eb_ast_node *left = eb_parse_addition(parser);
    if (!left) return NULL;

    while (true) {
        eb_compare_op op;
        bool negated = false;

        if (match(parser, TOK_EQ)) op = CMP_EQ;
        else if (match(parser, TOK_NE)) op = CMP_NE;
        else if (match(parser, TOK_LT)) op = CMP_LT;
        else if (match(parser, TOK_LE)) op = CMP_LE;
        else if (match(parser, TOK_GT)) op = CMP_GT;
        else if (match(parser, TOK_GE)) op = CMP_GE;
        else if (check(parser, TOK_IS)) {
            /* IS [NOT] NULL */
            advance(parser);
            negated = match(parser, TOK_NOT);
            if (!expect(parser, TOK_NULL, "NULL")) {
                eb_ast_node_destroy(left);
                return NULL;
            }
            eb_ast_node *node = eb_ast_node_create(AST_IS_NULL);
            node->u.is_null.expr = left;
            node->u.is_null.negated = negated;
            left = node;
            continue;
        } else if (check(parser, TOK_NOT) || check(parser, TOK_BETWEEN) ||
                   check(parser, TOK_IN) || check(parser, TOK_LIKE) ||
                   check(parser, TOK_ILIKE)) {
            negated = match(parser, TOK_NOT);

            if (match(parser, TOK_BETWEEN)) {
                /* BETWEEN low AND high */
                eb_ast_node *low = eb_parse_addition(parser);
                if (!low) {
                    eb_ast_node_destroy(left);
                    return NULL;
                }
                if (!expect(parser, TOK_AND, "AND")) {
                    eb_ast_node_destroy(left);
                    eb_ast_node_destroy(low);
                    return NULL;
                }
                eb_ast_node *high = eb_parse_addition(parser);
                if (!high) {
                    eb_ast_node_destroy(left);
                    eb_ast_node_destroy(low);
                    return NULL;
                }

                eb_ast_node *node = eb_ast_node_create(AST_BETWEEN);
                node->u.between.expr = left;
                node->u.between.low = low;
                node->u.between.high = high;
                node->u.between.negated = negated;
                left = node;
                continue;
            }

            if (match(parser, TOK_IN)) {
                /* IN (value, value, ...) or IN (subquery) */
                if (!expect(parser, TOK_LPAREN, "'('")) {
                    eb_ast_node_destroy(left);
                    return NULL;
                }

                eb_ast_node *node = eb_ast_node_create(AST_IN);
                node->u.in_expr.expr = left;
                node->u.in_expr.negated = negated;
                node->u.in_expr.values = eb_ast_list_create();

                if (check(parser, TOK_SELECT)) {
                    /* Subquery */
                    eb_ast_node *subq = eb_parse_select(parser);
                    if (!subq) {
                        eb_ast_node_destroy(node);
                        return NULL;
                    }
                    eb_ast_list_append(node->u.in_expr.values, subq);
                } else {
                    /* Value list */
                    do {
                        eb_ast_node *val = eb_parse_expression(parser);
                        if (!val) {
                            eb_ast_node_destroy(node);
                            return NULL;
                        }
                        eb_ast_list_append(node->u.in_expr.values, val);
                    } while (match(parser, TOK_COMMA));
                }

                if (!expect(parser, TOK_RPAREN, "')'")) {
                    eb_ast_node_destroy(node);
                    return NULL;
                }

                left = node;
                continue;
            }

            if (match(parser, TOK_LIKE) || match(parser, TOK_ILIKE)) {
                bool icase = parser->previous.type == TOK_ILIKE;

                eb_ast_node *pattern = eb_parse_addition(parser);
                if (!pattern) {
                    eb_ast_node_destroy(left);
                    return NULL;
                }

                eb_ast_node *node = eb_ast_node_create(AST_LIKE);
                node->u.like.expr = left;
                node->u.like.pattern = pattern;
                node->u.like.negated = negated;
                node->u.like.icase = icase;

                /* Optional ESCAPE */
                if (match(parser, TOK_ESCAPE)) {
                    node->u.like.escape = eb_parse_addition(parser);
                    if (!node->u.like.escape) {
                        eb_ast_node_destroy(node);
                        return NULL;
                    }
                }

                left = node;
                continue;
            }

            /* NOT was consumed but nothing followed - error */
            if (negated) {
                error(parser, "Expected BETWEEN, IN, LIKE after NOT");
                eb_ast_node_destroy(left);
                return NULL;
            }
            break;
        } else {
            break;
        }

        eb_ast_node *right = eb_parse_addition(parser);
        if (!right) {
            eb_ast_node_destroy(left);
            return NULL;
        }
        left = eb_ast_compare(op, left, right);
    }

    return left;
}

/* Parse NOT expression */
eb_ast_node *eb_parse_not_expr(eb_parser *parser) {
    if (match(parser, TOK_NOT)) {
        eb_ast_node *operand = eb_parse_not_expr(parser);
        if (!operand) return NULL;
        eb_ast_node *node = eb_ast_node_create(AST_NOT);
        node->u.not_expr.operand = operand;
        return node;
    }
    return eb_parse_comparison(parser);
}

/* Parse AND expression */
eb_ast_node *eb_parse_and_expr(eb_parser *parser) {
    eb_ast_node *left = eb_parse_not_expr(parser);
    if (!left) return NULL;

    while (match(parser, TOK_AND)) {
        eb_ast_node *right = eb_parse_not_expr(parser);
        if (!right) {
            eb_ast_node_destroy(left);
            return NULL;
        }
        eb_ast_node *node = eb_ast_node_create(AST_AND);
        node->u.logical.left = left;
        node->u.logical.right = right;
        left = node;
    }

    return left;
}

/* Parse OR expression */
eb_ast_node *eb_parse_or_expr(eb_parser *parser) {
    eb_ast_node *left = eb_parse_and_expr(parser);
    if (!left) return NULL;

    while (match(parser, TOK_OR)) {
        eb_ast_node *right = eb_parse_and_expr(parser);
        if (!right) {
            eb_ast_node_destroy(left);
            return NULL;
        }
        eb_ast_node *node = eb_ast_node_create(AST_OR);
        node->u.logical.left = left;
        node->u.logical.right = right;
        left = node;
    }

    return left;
}

/* Parse expression (entry point) */
eb_ast_node *eb_parse_expression(eb_parser *parser) {
    return eb_parse_or_expr(parser);
}

/* ============================================================================
 * Clause Parsing
 * ============================================================================ */

/* Parse table reference */
eb_ast_node *eb_parse_table_ref(eb_parser *parser) {
    eb_ast_node *table = NULL;

    if (match(parser, TOK_LPAREN)) {
        /* Subquery or parenthesized join */
        if (check(parser, TOK_SELECT)) {
            table = eb_parse_select(parser);
            if (!table) return NULL;
            eb_ast_node *subq = eb_ast_node_create(AST_SUBQUERY);
            subq->u.table_ref.subquery = table;
            table = subq;
        } else {
            table = eb_parse_table_ref(parser);
        }
        if (!expect(parser, TOK_RPAREN, "')'")) {
            eb_ast_node_destroy(table);
            return NULL;
        }
    } else if (check(parser, TOK_IDENTIFIER) || check(parser, TOK_QUOTED_ID)) {
        table = eb_ast_node_create(AST_TABLE_REF);
        table->u.table_ref.name = str_dup(parser->current.value.str_val.str,
                                         parser->current.value.str_val.len);
        advance(parser);
    } else {
        error(parser, "Expected table name");
        return NULL;
    }

    /* Optional alias */
    if (match(parser, TOK_AS)) {
        if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
            error(parser, "Expected alias name");
            eb_ast_node_destroy(table);
            return NULL;
        }
        table->u.table_ref.alias = str_dup(parser->current.value.str_val.str,
                                          parser->current.value.str_val.len);
        advance(parser);
    } else if (check(parser, TOK_IDENTIFIER) || check(parser, TOK_QUOTED_ID)) {
        /* Alias without AS keyword */
        table->u.table_ref.alias = str_dup(parser->current.value.str_val.str,
                                          parser->current.value.str_val.len);
        advance(parser);
    }

    return table;
}

/* Parse FROM clause with JOIN support */
eb_ast_node *eb_parse_from_clause(eb_parser *parser) {
    eb_ast_node *table = eb_parse_table_ref(parser);
    if (!table) return NULL;

    /* Parse JOINs */
    while (true) {
        eb_join_type join_type;
        bool natural = false;

        if (match(parser, TOK_NATURAL)) {
            natural = true;
        }

        if (match(parser, TOK_CROSS)) {
            if (!expect(parser, TOK_JOIN, "JOIN")) {
                eb_ast_node_destroy(table);
                return NULL;
            }
            join_type = JOIN_CROSS;
        } else if (match(parser, TOK_INNER)) {
            if (!expect(parser, TOK_JOIN, "JOIN")) {
                eb_ast_node_destroy(table);
                return NULL;
            }
            join_type = JOIN_INNER;
        } else if (match(parser, TOK_LEFT)) {
            match(parser, TOK_OUTER);
            if (!expect(parser, TOK_JOIN, "JOIN")) {
                eb_ast_node_destroy(table);
                return NULL;
            }
            join_type = JOIN_LEFT;
        } else if (match(parser, TOK_RIGHT)) {
            match(parser, TOK_OUTER);
            if (!expect(parser, TOK_JOIN, "JOIN")) {
                eb_ast_node_destroy(table);
                return NULL;
            }
            join_type = JOIN_RIGHT;
        } else if (match(parser, TOK_FULL)) {
            match(parser, TOK_OUTER);
            if (!expect(parser, TOK_JOIN, "JOIN")) {
                eb_ast_node_destroy(table);
                return NULL;
            }
            join_type = JOIN_FULL;
        } else if (match(parser, TOK_JOIN)) {
            join_type = JOIN_INNER;
        } else if (match(parser, TOK_COMMA)) {
            /* Implicit cross join */
            eb_ast_node *right = eb_parse_table_ref(parser);
            if (!right) {
                eb_ast_node_destroy(table);
                return NULL;
            }

            eb_ast_node *join = eb_ast_node_create(AST_JOIN);
            join->u.join.join_type = JOIN_CROSS;
            join->u.join.left = table;
            join->u.join.right = right;
            table = join;
            continue;
        } else {
            break;
        }

        if (!parser->config.allow_joins && join_type != JOIN_CROSS) {
            error(parser, "JOINs not allowed");
            eb_ast_node_destroy(table);
            return NULL;
        }

        eb_ast_node *right = eb_parse_table_ref(parser);
        if (!right) {
            eb_ast_node_destroy(table);
            return NULL;
        }

        eb_ast_node *join = eb_ast_node_create(AST_JOIN);
        join->u.join.join_type = join_type;
        join->u.join.left = table;
        join->u.join.right = right;

        /* Parse join condition */
        if (natural) {
            /* NATURAL join - no condition needed */
        } else if (join_type == JOIN_CROSS) {
            /* CROSS join - no condition */
        } else if (match(parser, TOK_ON)) {
            join->u.join.condition = eb_parse_expression(parser);
            if (!join->u.join.condition) {
                eb_ast_node_destroy(join);
                return NULL;
            }
        } else if (match(parser, TOK_USING)) {
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(join);
                return NULL;
            }
            join->u.join.using_cols = eb_ast_list_create();
            do {
                if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
                    error(parser, "Expected column name");
                    eb_ast_node_destroy(join);
                    return NULL;
                }
                eb_ast_node *col = eb_ast_column_ref(NULL,
                    str_dup(parser->current.value.str_val.str,
                           parser->current.value.str_val.len));
                advance(parser);
                eb_ast_list_append(join->u.join.using_cols, col);
            } while (match(parser, TOK_COMMA));
            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(join);
                return NULL;
            }
        } else {
            error(parser, "Expected ON or USING clause");
            eb_ast_node_destroy(join);
            return NULL;
        }

        table = join;
    }

    return table;
}

/* Parse WHERE clause */
eb_ast_node *eb_parse_where_clause(eb_parser *parser) {
    return eb_parse_expression(parser);
}

/* Parse GROUP BY */
eb_ast_list *eb_parse_group_by(eb_parser *parser) {
    eb_ast_list *list = eb_ast_list_create();

    do {
        eb_ast_node *expr = eb_parse_expression(parser);
        if (!expr) {
            eb_ast_list_destroy(list);
            return NULL;
        }
        eb_ast_list_append(list, expr);
    } while (match(parser, TOK_COMMA));

    return list;
}

/* Parse HAVING clause */
eb_ast_node *eb_parse_having_clause(eb_parser *parser) {
    return eb_parse_expression(parser);
}

/* Parse ORDER BY */
eb_ast_list *eb_parse_order_by(eb_parser *parser) {
    eb_ast_list *list = eb_ast_list_create();

    do {
        eb_ast_node *item = eb_ast_node_create(AST_ORDER_BY);
        item->u.order_item.expr = eb_parse_expression(parser);
        if (!item->u.order_item.expr) {
            eb_ast_node_destroy(item);
            eb_ast_list_destroy(list);
            return NULL;
        }

        /* Direction */
        if (match(parser, TOK_DESC)) {
            item->u.order_item.direction = ORDER_DESC;
        } else {
            match(parser, TOK_ASC);
            item->u.order_item.direction = ORDER_ASC;
        }

        /* NULLS FIRST/LAST */
        if (match(parser, TOK_NULLS)) {
            if (match(parser, TOK_FIRST)) {
                item->u.order_item.nulls = NULLS_FIRST;
            } else if (match(parser, TOK_LAST)) {
                item->u.order_item.nulls = NULLS_LAST;
            } else {
                error(parser, "Expected FIRST or LAST");
                eb_ast_node_destroy(item);
                eb_ast_list_destroy(list);
                return NULL;
            }
        }

        eb_ast_list_append(list, item);
    } while (match(parser, TOK_COMMA));

    return list;
}

/* Parse LIMIT clause */
eb_ast_node *eb_parse_limit_clause(eb_parser *parser) {
    return eb_parse_expression(parser);
}

/* Parse column list */
eb_ast_list *eb_parse_column_list(eb_parser *parser) {
    eb_ast_list *list = eb_ast_list_create();

    do {
        if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
            error(parser, "Expected column name");
            eb_ast_list_destroy(list);
            return NULL;
        }
        eb_ast_node *col = eb_ast_column_ref(NULL,
            str_dup(parser->current.value.str_val.str,
                   parser->current.value.str_val.len));
        advance(parser);
        eb_ast_list_append(list, col);
    } while (match(parser, TOK_COMMA));

    return list;
}

/* Parse value list */
eb_ast_list *eb_parse_value_list(eb_parser *parser) {
    eb_ast_list *list = eb_ast_list_create();

    do {
        eb_ast_node *val = eb_parse_expression(parser);
        if (!val) {
            eb_ast_list_destroy(list);
            return NULL;
        }
        eb_ast_list_append(list, val);
    } while (match(parser, TOK_COMMA));

    return list;
}

/* ============================================================================
 * Statement Parsing
 * ============================================================================ */

/* Parse SELECT statement */
eb_ast_node *eb_parse_select(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_SELECT);

    /* DISTINCT or ALL */
    if (match(parser, TOK_DISTINCT)) {
        node->u.select.distinct = true;
    } else if (match(parser, TOK_ALL)) {
        node->u.select.all = true;
    }

    /* Result columns */
    node->u.select.columns = eb_ast_list_create();
    do {
        eb_ast_node *col;

        if (check(parser, TOK_STAR)) {
            col = eb_ast_node_create(AST_STAR);
            advance(parser);
        } else {
            col = eb_parse_expression(parser);
            if (!col) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            /* Optional alias */
            if (match(parser, TOK_AS)) {
                if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
                    error(parser, "Expected alias name");
                    eb_ast_node_destroy(node);
                    return NULL;
                }
                eb_ast_node *alias_node = eb_ast_node_create(AST_ALIAS);
                alias_node->u.alias.expr = col;
                alias_node->u.alias.alias = str_dup(parser->current.value.str_val.str,
                                                   parser->current.value.str_val.len);
                advance(parser);
                col = alias_node;
            } else if (check(parser, TOK_IDENTIFIER) || check(parser, TOK_QUOTED_ID)) {
                /* Alias without AS */
                eb_ast_node *alias_node = eb_ast_node_create(AST_ALIAS);
                alias_node->u.alias.expr = col;
                alias_node->u.alias.alias = str_dup(parser->current.value.str_val.str,
                                                   parser->current.value.str_val.len);
                advance(parser);
                col = alias_node;
            }
        }

        eb_ast_list_append(node->u.select.columns, col);

        if ((int)node->u.select.columns->count > parser->config.max_columns) {
            error(parser, "Too many columns in SELECT");
            eb_ast_node_destroy(node);
            return NULL;
        }
    } while (match(parser, TOK_COMMA));

    /* FROM clause */
    if (match(parser, TOK_FROM)) {
        node->u.select.from = eb_parse_from_clause(parser);
        if (!node->u.select.from) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* WHERE clause */
    if (match(parser, TOK_WHERE)) {
        node->u.select.where = eb_parse_where_clause(parser);
        if (!node->u.select.where) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* GROUP BY clause */
    if (match(parser, TOK_GROUP)) {
        if (!expect(parser, TOK_BY, "BY")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.select.group_by = eb_parse_group_by(parser);
        if (!node->u.select.group_by) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* HAVING clause */
    if (match(parser, TOK_HAVING)) {
        node->u.select.having = eb_parse_having_clause(parser);
        if (!node->u.select.having) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* ORDER BY clause */
    if (match(parser, TOK_ORDER)) {
        if (!expect(parser, TOK_BY, "BY")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.select.order_by = eb_parse_order_by(parser);
        if (!node->u.select.order_by) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* LIMIT clause */
    if (match(parser, TOK_LIMIT)) {
        node->u.select.limit = eb_parse_limit_clause(parser);
        if (!node->u.select.limit) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* OFFSET clause */
    if (match(parser, TOK_OFFSET)) {
        node->u.select.offset = eb_parse_expression(parser);
        if (!node->u.select.offset) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    return node;
}

/* Parse INSERT statement */
eb_ast_node *eb_parse_insert(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_INSERT);

    if (!expect(parser, TOK_INTO, "INTO")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    /* Table name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.insert.table = str_dup(parser->current.value.str_val.str,
                                  parser->current.value.str_val.len);
    advance(parser);

    /* Optional column list */
    if (match(parser, TOK_LPAREN)) {
        node->u.insert.columns = eb_parse_column_list(parser);
        if (!node->u.insert.columns) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        if (!expect(parser, TOK_RPAREN, "')'")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* VALUES or subquery */
    if (match(parser, TOK_VALUES)) {
        node->u.insert.values = eb_ast_list_create();
        int row_count = 0;

        do {
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_list *row = eb_parse_value_list(parser);
            if (!row) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            /* Wrap in value list node */
            eb_ast_node *row_node = eb_ast_node_create(AST_VALUE_LIST);
            /* Store row as a sub-list - we'll use the list itself */
            for (size_t i = 0; i < row->count; i++) {
                eb_ast_list_append(node->u.insert.values, row->items[i]);
            }
            free(row->items);
            free(row);

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            row_count++;
            if (row_count > parser->config.max_values) {
                error(parser, "Too many VALUES rows");
                eb_ast_node_destroy(node);
                return NULL;
            }
        } while (match(parser, TOK_COMMA));
    } else if (check(parser, TOK_SELECT)) {
        /* INSERT ... SELECT */
        eb_ast_node *subq = eb_parse_select(parser);
        if (!subq) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.insert.values = eb_ast_list_create();
        eb_ast_list_append(node->u.insert.values, subq);
    } else {
        error(parser, "Expected VALUES or SELECT");
        eb_ast_node_destroy(node);
        return NULL;
    }

    /* ON CONFLICT */
    if (match(parser, TOK_ON)) {
        if (!expect(parser, TOK_CONFLICT, "CONFLICT")) {
            eb_ast_node_destroy(node);
            return NULL;
        }

        if (match(parser, TOK_DO)) {
            if (match(parser, TOK_NOTHING)) {
                /* ON CONFLICT DO NOTHING */
                node->u.insert.on_conflict = eb_ast_null();
            } else if (match(parser, TOK_UPDATE)) {
                /* ON CONFLICT DO UPDATE */
                /* Parse SET assignments */
                if (!expect(parser, TOK_SET, "SET")) {
                    eb_ast_node_destroy(node);
                    return NULL;
                }
                /* TODO: Parse conflict update assignments */
                error(parser, "ON CONFLICT DO UPDATE not fully implemented");
                eb_ast_node_destroy(node);
                return NULL;
            } else {
                error(parser, "Expected NOTHING or UPDATE");
                eb_ast_node_destroy(node);
                return NULL;
            }
        }
    }

    /* RETURNING */
    if (match(parser, TOK_RETURNING)) {
        node->u.insert.returning = eb_ast_list_create();
        do {
            eb_ast_node *col = eb_parse_expression(parser);
            if (!col) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            eb_ast_list_append(node->u.insert.returning, col);
        } while (match(parser, TOK_COMMA));
    }

    return node;
}

/* Parse UPDATE statement */
eb_ast_node *eb_parse_update(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_UPDATE);

    /* Table name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.update.table = str_dup(parser->current.value.str_val.str,
                                  parser->current.value.str_val.len);
    advance(parser);

    /* SET */
    if (!expect(parser, TOK_SET, "SET")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    /* Assignments */
    node->u.update.assignments = eb_ast_list_create();
    do {
        if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
            error(parser, "Expected column name");
            eb_ast_node_destroy(node);
            return NULL;
        }

        eb_ast_node *assign = eb_ast_node_create(AST_ASSIGNMENT);
        assign->u.assignment.column = str_dup(parser->current.value.str_val.str,
                                             parser->current.value.str_val.len);
        advance(parser);

        if (!expect(parser, TOK_EQ, "'='")) {
            eb_ast_node_destroy(assign);
            eb_ast_node_destroy(node);
            return NULL;
        }

        assign->u.assignment.value = eb_parse_expression(parser);
        if (!assign->u.assignment.value) {
            eb_ast_node_destroy(assign);
            eb_ast_node_destroy(node);
            return NULL;
        }

        eb_ast_list_append(node->u.update.assignments, assign);
    } while (match(parser, TOK_COMMA));

    /* WHERE clause */
    if (match(parser, TOK_WHERE)) {
        node->u.update.where = eb_parse_where_clause(parser);
        if (!node->u.update.where) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* RETURNING */
    if (match(parser, TOK_RETURNING)) {
        node->u.update.returning = eb_ast_list_create();
        do {
            eb_ast_node *col = eb_parse_expression(parser);
            if (!col) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            eb_ast_list_append(node->u.update.returning, col);
        } while (match(parser, TOK_COMMA));
    }

    return node;
}

/* Parse DELETE statement */
eb_ast_node *eb_parse_delete(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_DELETE);

    if (!expect(parser, TOK_FROM, "FROM")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    /* Table name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.delete_stmt.table = str_dup(parser->current.value.str_val.str,
                                       parser->current.value.str_val.len);
    advance(parser);

    /* WHERE clause */
    if (match(parser, TOK_WHERE)) {
        node->u.delete_stmt.where = eb_parse_where_clause(parser);
        if (!node->u.delete_stmt.where) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* RETURNING */
    if (match(parser, TOK_RETURNING)) {
        node->u.delete_stmt.returning = eb_ast_list_create();
        do {
            eb_ast_node *col = eb_parse_expression(parser);
            if (!col) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            eb_ast_list_append(node->u.delete_stmt.returning, col);
        } while (match(parser, TOK_COMMA));
    }

    return node;
}

/* Parse column definition */
static eb_ast_node *parse_column_def(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_COLUMN_DEF);

    /* Column name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected column name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.column_def.name = str_dup(parser->current.value.str_val.str,
                                     parser->current.value.str_val.len);
    advance(parser);

    /* Data type */
    switch (parser->current.type) {
        case TOK_INTEGER_TYPE: node->u.column_def.data_type = TYPE_INTEGER; break;
        case TOK_BIGINT: node->u.column_def.data_type = TYPE_BIGINT; break;
        case TOK_SMALLINT: node->u.column_def.data_type = TYPE_SMALLINT; break;
        case TOK_REAL: node->u.column_def.data_type = TYPE_REAL; break;
        case TOK_DOUBLE: node->u.column_def.data_type = TYPE_DOUBLE; break;
        case TOK_DECIMAL:
        case TOK_NUMERIC: node->u.column_def.data_type = TYPE_DECIMAL; break;
        case TOK_TEXT: node->u.column_def.data_type = TYPE_TEXT; break;
        case TOK_VARCHAR: node->u.column_def.data_type = TYPE_VARCHAR; break;
        case TOK_CHAR: node->u.column_def.data_type = TYPE_CHAR; break;
        case TOK_BLOB_TYPE: node->u.column_def.data_type = TYPE_BLOB; break;
        case TOK_BOOLEAN: node->u.column_def.data_type = TYPE_BOOLEAN; break;
        case TOK_DATE: node->u.column_def.data_type = TYPE_DATE; break;
        case TOK_TIME: node->u.column_def.data_type = TYPE_TIME; break;
        case TOK_TIMESTAMP: node->u.column_def.data_type = TYPE_TIMESTAMP; break;
        case TOK_DATETIME: node->u.column_def.data_type = TYPE_DATETIME; break;
        case TOK_JSON: node->u.column_def.data_type = TYPE_JSON; break;
        default:
            error(parser, "Expected data type");
            eb_ast_node_destroy(node);
            return NULL;
    }
    advance(parser);

    /* Optional precision/length */
    if (match(parser, TOK_LPAREN)) {
        if (!check(parser, TOK_INTEGER)) {
            error(parser, "Expected integer");
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.column_def.precision = (int)parser->current.value.int_val;
        advance(parser);

        if (match(parser, TOK_COMMA)) {
            if (!check(parser, TOK_INTEGER)) {
                error(parser, "Expected integer");
                eb_ast_node_destroy(node);
                return NULL;
            }
            node->u.column_def.scale = (int)parser->current.value.int_val;
            advance(parser);
        }

        if (!expect(parser, TOK_RPAREN, "')'")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
    }

    /* Column constraints */
    node->u.column_def.constraints = eb_ast_list_create();
    while (true) {
        eb_ast_node *constraint = NULL;

        if (match(parser, TOK_PRIMARY)) {
            if (!expect(parser, TOK_KEY, "KEY")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_PRIMARY_KEY;
        } else if (match(parser, TOK_NOT)) {
            if (!expect(parser, TOK_NULL, "NULL")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_NOT_NULL;
        } else if (match(parser, TOK_UNIQUE)) {
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_UNIQUE;
        } else if (match(parser, TOK_DEFAULT)) {
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_DEFAULT;
            constraint->u.constraint.expr = eb_parse_expression(parser);
            if (!constraint->u.constraint.expr) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }
        } else if (match(parser, TOK_CHECK)) {
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_CHECK;
            constraint->u.constraint.expr = eb_parse_expression(parser);
            if (!constraint->u.constraint.expr) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }
            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }
        } else if (match(parser, TOK_REFERENCES)) {
            /* FOREIGN KEY */
            constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_FOREIGN_KEY;

            if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
                error(parser, "Expected table name");
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }
            constraint->u.constraint.ref_table =
                str_dup(parser->current.value.str_val.str,
                       parser->current.value.str_val.len);
            advance(parser);

            if (match(parser, TOK_LPAREN)) {
                constraint->u.constraint.ref_columns = eb_parse_column_list(parser);
                if (!expect(parser, TOK_RPAREN, "')'")) {
                    eb_ast_node_destroy(constraint);
                    eb_ast_node_destroy(node);
                    return NULL;
                }
            }
        } else {
            break;
        }

        if (constraint) {
            eb_ast_list_append(node->u.column_def.constraints, constraint);
        }
    }

    return node;
}

/* Parse CREATE TABLE statement */
eb_ast_node *eb_parse_create_table(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_CREATE_TABLE);

    /* IF NOT EXISTS */
    if (match(parser, TOK_IF)) {
        if (!expect(parser, TOK_NOT, "NOT")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        if (!expect(parser, TOK_EXISTS, "EXISTS")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.create_table.if_not_exists = true;
    }

    /* Table name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.create_table.name = str_dup(parser->current.value.str_val.str,
                                       parser->current.value.str_val.len);
    advance(parser);

    /* Column definitions */
    if (!expect(parser, TOK_LPAREN, "'('")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    node->u.create_table.columns = eb_ast_list_create();
    node->u.create_table.constraints = eb_ast_list_create();

    do {
        /* Check for table-level constraint */
        if (match(parser, TOK_PRIMARY)) {
            if (!expect(parser, TOK_KEY, "KEY")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_node *constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_PRIMARY_KEY;
            constraint->u.constraint.ref_columns = eb_parse_column_list(parser);

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_list_append(node->u.create_table.constraints, constraint);
        } else if (match(parser, TOK_FOREIGN)) {
            if (!expect(parser, TOK_KEY, "KEY")) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_node *constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_FOREIGN_KEY;
            constraint->u.constraint.ref_columns = eb_parse_column_list(parser);

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }

            if (!expect(parser, TOK_REFERENCES, "REFERENCES")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }

            if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
                error(parser, "Expected table name");
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }
            constraint->u.constraint.ref_table =
                str_dup(parser->current.value.str_val.str,
                       parser->current.value.str_val.len);
            advance(parser);

            eb_ast_list_append(node->u.create_table.constraints, constraint);
        } else if (match(parser, TOK_UNIQUE)) {
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_node *constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_UNIQUE;
            constraint->u.constraint.ref_columns = eb_parse_column_list(parser);

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_list_append(node->u.create_table.constraints, constraint);
        } else if (match(parser, TOK_CHECK)) {
            if (!expect(parser, TOK_LPAREN, "'('")) {
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_node *constraint = eb_ast_node_create(AST_CONSTRAINT);
            constraint->u.constraint.constraint_type = CONSTRAINT_CHECK;
            constraint->u.constraint.expr = eb_parse_expression(parser);

            if (!expect(parser, TOK_RPAREN, "')'")) {
                eb_ast_node_destroy(constraint);
                eb_ast_node_destroy(node);
                return NULL;
            }

            eb_ast_list_append(node->u.create_table.constraints, constraint);
        } else {
            /* Column definition */
            eb_ast_node *col = parse_column_def(parser);
            if (!col) {
                eb_ast_node_destroy(node);
                return NULL;
            }
            eb_ast_list_append(node->u.create_table.columns, col);
        }
    } while (match(parser, TOK_COMMA));

    if (!expect(parser, TOK_RPAREN, "')'")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    return node;
}

/* Parse DROP TABLE statement */
eb_ast_node *eb_parse_drop_table(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_DROP_TABLE);

    /* IF EXISTS */
    if (match(parser, TOK_IF)) {
        if (!expect(parser, TOK_EXISTS, "EXISTS")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.drop_table.if_exists = true;
    }

    /* Table name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.drop_table.name = str_dup(parser->current.value.str_val.str,
                                     parser->current.value.str_val.len);
    advance(parser);

    /* CASCADE */
    if (match(parser, TOK_CASCADE)) {
        node->u.drop_table.cascade = true;
    }

    return node;
}

/* Parse CREATE INDEX statement */
eb_ast_node *eb_parse_create_index(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_CREATE_INDEX);

    /* UNIQUE */
    if (match(parser, TOK_UNIQUE)) {
        node->u.create_index.unique = true;
    }

    if (!expect(parser, TOK_INDEX, "INDEX")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    /* IF NOT EXISTS */
    if (match(parser, TOK_IF)) {
        if (!expect(parser, TOK_NOT, "NOT")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        if (!expect(parser, TOK_EXISTS, "EXISTS")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        node->u.create_index.if_not_exists = true;
    }

    /* Index name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected index name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.create_index.name = str_dup(parser->current.value.str_val.str,
                                       parser->current.value.str_val.len);
    advance(parser);

    /* ON table */
    if (!expect(parser, TOK_ON, "ON")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected table name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.create_index.table = str_dup(parser->current.value.str_val.str,
                                        parser->current.value.str_val.len);
    advance(parser);

    /* Column list */
    if (!expect(parser, TOK_LPAREN, "'('")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    node->u.create_index.columns = eb_parse_column_list(parser);
    if (!node->u.create_index.columns) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    if (!expect(parser, TOK_RPAREN, "')'")) {
        eb_ast_node_destroy(node);
        return NULL;
    }

    return node;
}

/* Parse DROP INDEX statement */
eb_ast_node *eb_parse_drop_index(eb_parser *parser) {
    eb_ast_node *node = eb_ast_node_create(AST_DROP_INDEX);

    /* IF EXISTS */
    if (match(parser, TOK_IF)) {
        if (!expect(parser, TOK_EXISTS, "EXISTS")) {
            eb_ast_node_destroy(node);
            return NULL;
        }
        /* Store in a flag if needed */
    }

    /* Index name */
    if (!check(parser, TOK_IDENTIFIER) && !check(parser, TOK_QUOTED_ID)) {
        error(parser, "Expected index name");
        eb_ast_node_destroy(node);
        return NULL;
    }
    node->u.create_index.name = str_dup(parser->current.value.str_val.str,
                                       parser->current.value.str_val.len);
    advance(parser);

    return node;
}

/* Parse statement */
static eb_ast_node *parse_statement(eb_parser *parser) {
    if (match(parser, TOK_SELECT)) {
        return eb_parse_select(parser);
    }
    if (match(parser, TOK_INSERT)) {
        return eb_parse_insert(parser);
    }
    if (match(parser, TOK_UPDATE)) {
        return eb_parse_update(parser);
    }
    if (match(parser, TOK_DELETE)) {
        return eb_parse_delete(parser);
    }
    if (match(parser, TOK_CREATE)) {
        if (match(parser, TOK_TABLE)) {
            return eb_parse_create_table(parser);
        }
        if (check(parser, TOK_UNIQUE) || check(parser, TOK_INDEX)) {
            return eb_parse_create_index(parser);
        }
        error(parser, "Expected TABLE or INDEX after CREATE");
        return NULL;
    }
    if (match(parser, TOK_DROP)) {
        if (match(parser, TOK_TABLE)) {
            return eb_parse_drop_table(parser);
        }
        if (match(parser, TOK_INDEX)) {
            return eb_parse_drop_index(parser);
        }
        error(parser, "Expected TABLE or INDEX after DROP");
        return NULL;
    }
    if (match(parser, TOK_BEGIN)) {
        eb_ast_node *node = eb_ast_node_create(AST_BEGIN);
        match(parser, TOK_TRANSACTION);
        match(parser, TOK_WORK);
        return node;
    }
    if (match(parser, TOK_COMMIT)) {
        eb_ast_node *node = eb_ast_node_create(AST_COMMIT);
        match(parser, TOK_TRANSACTION);
        match(parser, TOK_WORK);
        return node;
    }
    if (match(parser, TOK_ROLLBACK)) {
        eb_ast_node *node = eb_ast_node_create(AST_ROLLBACK);
        match(parser, TOK_TRANSACTION);
        match(parser, TOK_WORK);
        return node;
    }

    error(parser, "Expected statement");
    return NULL;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

/* Default configuration */
eb_parser_config eb_parser_default_config(void) {
    return (eb_parser_config){
        .max_depth = 100,
        .max_columns = 1000,
        .max_values = 10000,
        .allow_subqueries = true,
        .allow_joins = true,
        .allow_unions = true,
        .strict_mode = false,
    };
}

/* Initialize parser */
void eb_parser_init(eb_parser *parser, const char *sql, size_t len) {
    eb_parser_init_config(parser, sql, len, NULL);
}

/* Initialize with configuration */
void eb_parser_init_config(eb_parser *parser, const char *sql, size_t len,
                           const eb_parser_config *config) {
    memset(parser, 0, sizeof(*parser));
    eb_lexer_init(&parser->lexer, sql, len);

    if (config) {
        parser->config = *config;
    } else {
        parser->config = eb_parser_default_config();
    }

    parser->depth = 0;
    parser->param_count = 0;
    parser->error = PARSE_OK;
    parser->panic_mode = false;

    /* Prime the parser with first token */
    advance(parser);
}

/* Set arena allocator */
void eb_parser_set_arena(eb_parser *parser, void *arena) {
    parser->arena = arena;
}

/* Parse single statement */
eb_ast_node *eb_parser_parse(eb_parser *parser) {
    if (parser->panic_mode) return NULL;
    if (check(parser, TOK_EOF)) return NULL;

    eb_ast_node *stmt = parse_statement(parser);

    /* Consume optional semicolon */
    match(parser, TOK_SEMICOLON);

    if (parser->panic_mode) {
        synchronize(parser);
        return NULL;
    }

    return stmt;
}

/* Parse multiple statements */
eb_ast_list *eb_parser_parse_multi(eb_parser *parser) {
    eb_ast_list *stmts = eb_ast_list_create();

    while (!check(parser, TOK_EOF) && !parser->panic_mode) {
        eb_ast_node *stmt = eb_parser_parse(parser);
        if (stmt) {
            eb_ast_list_append(stmts, stmt);
        }
        if (parser->panic_mode) {
            synchronize(parser);
        }
    }

    return stmts;
}

/* Check if parsing succeeded */
bool eb_parser_ok(eb_parser *parser) {
    return parser->error == PARSE_OK && !parser->panic_mode;
}

/* Get error code */
eb_parse_error eb_parser_error(eb_parser *parser) {
    return parser->error;
}

/* Get error message */
const char *eb_parser_error_msg(eb_parser *parser) {
    return parser->error_msg;
}

/* Get error position */
eb_token_pos eb_parser_error_pos(eb_parser *parser) {
    return parser->error_pos;
}

/* Format error with context */
char *eb_parser_format_error(eb_parser *parser, const char *source) {
    char *buf = malloc(1024);
    if (!buf) return NULL;

    int line = parser->error_pos.line;
    int col = parser->error_pos.column;

    /* Find line start */
    const char *line_start = source;
    int current_line = 1;
    while (*line_start && current_line < line) {
        if (*line_start == '\n') current_line++;
        line_start++;
    }

    /* Find line end */
    const char *line_end = line_start;
    while (*line_end && *line_end != '\n') line_end++;

    /* Copy line */
    int line_len = (int)(line_end - line_start);
    if (line_len > 80) line_len = 80;

    snprintf(buf, 1024,
             "Error at line %d, column %d: %s\n"
             "%.*s\n"
             "%*s^\n",
             line, col, parser->error_msg,
             line_len, line_start,
             col - 1, "");

    return buf;
}

/* Error name */
const char *eb_parse_error_name(eb_parse_error error) {
    switch (error) {
        case PARSE_OK: return "OK";
        case PARSE_ERROR_UNEXPECTED_TOKEN: return "UNEXPECTED_TOKEN";
        case PARSE_ERROR_EXPECTED_TOKEN: return "EXPECTED_TOKEN";
        case PARSE_ERROR_INVALID_SYNTAX: return "INVALID_SYNTAX";
        case PARSE_ERROR_UNTERMINATED_STRING: return "UNTERMINATED_STRING";
        case PARSE_ERROR_INVALID_NUMBER: return "INVALID_NUMBER";
        case PARSE_ERROR_NESTED_TOO_DEEP: return "NESTED_TOO_DEEP";
        case PARSE_ERROR_OUT_OF_MEMORY: return "OUT_OF_MEMORY";
        case PARSE_ERROR_INVALID_EXPRESSION: return "INVALID_EXPRESSION";
        case PARSE_ERROR_INVALID_STATEMENT: return "INVALID_STATEMENT";
        case PARSE_ERROR_DUPLICATE_COLUMN: return "DUPLICATE_COLUMN";
        case PARSE_ERROR_MISSING_TABLE: return "MISSING_TABLE";
        case PARSE_ERROR_MISSING_COLUMN: return "MISSING_COLUMN";
        case PARSE_ERROR_INVALID_JOIN: return "INVALID_JOIN";
        case PARSE_ERROR_INVALID_ORDER: return "INVALID_ORDER";
        case PARSE_ERROR_INVALID_GROUP: return "INVALID_GROUP";
        case PARSE_ERROR_INVALID_CONSTRAINT: return "INVALID_CONSTRAINT";
        default: return "UNKNOWN";
    }
}
