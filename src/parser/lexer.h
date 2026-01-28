/*
 * EBLite - SQL Lexer
 *
 * Tokenizer for SQL statements with:
 * - All SQL keywords and operators
 * - String/number/identifier literals
 * - Position tracking for error messages
 */

#ifndef EBLITE_PARSER_LEXER_H
#define EBLITE_PARSER_LEXER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Token types */
typedef enum eb_token_type {
    /* Special tokens */
    TOK_EOF = 0,
    TOK_ERROR,
    TOK_COMMENT,

    /* Literals */
    TOK_INTEGER,        /* 123, -456 */
    TOK_FLOAT,          /* 1.23, -4.56e7 */
    TOK_STRING,         /* 'hello', "world" */
    TOK_BLOB,           /* X'48454C4C4F' */
    TOK_IDENTIFIER,     /* table_name, column */
    TOK_QUOTED_ID,      /* "table name", `column` */
    TOK_PARAMETER,      /* ?, $1, :name */

    /* Operators */
    TOK_PLUS,           /* + */
    TOK_MINUS,          /* - */
    TOK_STAR,           /* * */
    TOK_SLASH,          /* / */
    TOK_PERCENT,        /* % */
    TOK_EQ,             /* = */
    TOK_NE,             /* <>, != */
    TOK_LT,             /* < */
    TOK_LE,             /* <= */
    TOK_GT,             /* > */
    TOK_GE,             /* >= */
    TOK_CONCAT,         /* || */
    TOK_ARROW,          /* -> (JSON) */
    TOK_ARROW2,         /* ->> (JSON) */
    TOK_AT,             /* @ */
    TOK_HASH,           /* # */
    TOK_BITAND,         /* & */
    TOK_BITOR,          /* | */
    TOK_BITNOT,         /* ~ */
    TOK_LSHIFT,         /* << */
    TOK_RSHIFT,         /* >> */

    /* Punctuation */
    TOK_LPAREN,         /* ( */
    TOK_RPAREN,         /* ) */
    TOK_LBRACKET,       /* [ */
    TOK_RBRACKET,       /* ] */
    TOK_LBRACE,         /* { */
    TOK_RBRACE,         /* } */
    TOK_COMMA,          /* , */
    TOK_SEMICOLON,      /* ; */
    TOK_DOT,            /* . */
    TOK_COLON,          /* : */
    TOK_COLONCOLON,     /* :: (cast) */

    /* Keywords - DDL */
    TOK_CREATE,
    TOK_DROP,
    TOK_ALTER,
    TOK_TABLE,
    TOK_INDEX,
    TOK_VIEW,
    TOK_DATABASE,
    TOK_SCHEMA,
    TOK_IF,
    TOK_EXISTS,
    TOK_CONSTRAINT,
    TOK_PRIMARY,
    TOK_FOREIGN,
    TOK_KEY,
    TOK_REFERENCES,
    TOK_UNIQUE,
    TOK_CHECK,
    TOK_DEFAULT,
    TOK_CASCADE,
    TOK_RESTRICT,
    TOK_ON,
    TOK_DELETE,
    TOK_UPDATE,

    /* Keywords - DML */
    TOK_SELECT,
    TOK_INSERT,
    TOK_INTO,
    TOK_VALUES,
    TOK_SET,
    TOK_FROM,
    TOK_WHERE,
    TOK_AND,
    TOK_OR,
    TOK_NOT,
    TOK_IN,
    TOK_BETWEEN,
    TOK_LIKE,
    TOK_ILIKE,
    TOK_GLOB,
    TOK_REGEXP,
    TOK_ESCAPE,
    TOK_IS,
    TOK_NULL,
    TOK_TRUE,
    TOK_FALSE,

    /* Keywords - Joins */
    TOK_JOIN,
    TOK_INNER,
    TOK_LEFT,
    TOK_RIGHT,
    TOK_FULL,
    TOK_OUTER,
    TOK_CROSS,
    TOK_NATURAL,
    TOK_USING,

    /* Keywords - Grouping/Ordering */
    TOK_GROUP,
    TOK_BY,
    TOK_HAVING,
    TOK_ORDER,
    TOK_ASC,
    TOK_DESC,
    TOK_NULLS,
    TOK_FIRST,
    TOK_LAST,
    TOK_LIMIT,
    TOK_OFFSET,
    TOK_FETCH,
    TOK_NEXT,
    TOK_ROW,
    TOK_ROWS,
    TOK_ONLY,

    /* Keywords - Set Operations */
    TOK_UNION,
    TOK_INTERSECT,
    TOK_EXCEPT,
    TOK_ALL,
    TOK_DISTINCT,

    /* Keywords - Subqueries */
    TOK_ANY,
    TOK_SOME,
    TOK_EVERY,

    /* Keywords - Aggregate Functions */
    TOK_COUNT,
    TOK_SUM,
    TOK_AVG,
    TOK_MIN,
    TOK_MAX,

    /* Keywords - Data Types */
    TOK_INTEGER_TYPE,
    TOK_BIGINT,
    TOK_SMALLINT,
    TOK_REAL,
    TOK_DOUBLE,
    TOK_FLOAT_TYPE,
    TOK_DECIMAL,
    TOK_NUMERIC,
    TOK_TEXT,
    TOK_VARCHAR,
    TOK_CHAR,
    TOK_BLOB_TYPE,
    TOK_BOOLEAN,
    TOK_DATE,
    TOK_TIME,
    TOK_TIMESTAMP,
    TOK_DATETIME,
    TOK_JSON,

    /* Keywords - Transactions */
    TOK_BEGIN,
    TOK_COMMIT,
    TOK_ROLLBACK,
    TOK_SAVEPOINT,
    TOK_RELEASE,
    TOK_TRANSACTION,
    TOK_WORK,
    TOK_ISOLATION,
    TOK_LEVEL,
    TOK_READ,
    TOK_WRITE,
    TOK_COMMITTED,
    TOK_UNCOMMITTED,
    TOK_REPEATABLE,
    TOK_SERIALIZABLE,

    /* Keywords - Other */
    TOK_AS,
    TOK_CASE,
    TOK_WHEN,
    TOK_THEN,
    TOK_ELSE,
    TOK_END,
    TOK_CAST,
    TOK_COLLATE,
    TOK_EXPLAIN,
    TOK_ANALYZE,
    TOK_WITH,
    TOK_RECURSIVE,
    TOK_RETURNING,
    TOK_CONFLICT,
    TOK_DO,
    TOK_NOTHING,
    TOK_REPLACE,

    TOK_COUNT_TYPES     /* Number of token types */
} eb_token_type;

/* Token position in source */
typedef struct eb_token_pos {
    int line;           /* Line number (1-based) */
    int column;         /* Column number (1-based) */
    size_t offset;      /* Byte offset in source */
} eb_token_pos;

/* Token */
typedef struct eb_token {
    eb_token_type type;
    eb_token_pos start;
    eb_token_pos end;

    /* Token value */
    union {
        int64_t int_val;        /* For TOK_INTEGER */
        double float_val;       /* For TOK_FLOAT */
        struct {
            const char *str;    /* Pointer into source or allocated */
            size_t len;         /* String length */
            bool allocated;     /* True if str needs freeing */
        } str_val;              /* For strings/identifiers */
    } value;
} eb_token;

/* Lexer state */
typedef struct eb_lexer {
    const char *source;     /* Source SQL string */
    size_t length;          /* Source length */
    size_t pos;             /* Current position */
    int line;               /* Current line */
    int column;             /* Current column */

    /* Error state */
    bool has_error;
    char error_msg[256];

    /* Lookahead buffer */
    eb_token lookahead;
    bool has_lookahead;
} eb_lexer;

/* ============================================================================
 * Lexer API
 * ============================================================================ */

/* Initialize lexer */
void eb_lexer_init(eb_lexer *lexer, const char *sql, size_t len);

/* Get next token */
eb_token eb_lexer_next(eb_lexer *lexer);

/* Peek at next token without consuming */
eb_token eb_lexer_peek(eb_lexer *lexer);

/* Check if token matches type */
bool eb_lexer_match(eb_lexer *lexer, eb_token_type type);

/* Expect specific token type (error if mismatch) */
bool eb_lexer_expect(eb_lexer *lexer, eb_token_type type);

/* Skip whitespace and comments */
void eb_lexer_skip_whitespace(eb_lexer *lexer);

/* Get current position */
eb_token_pos eb_lexer_position(eb_lexer *lexer);

/* Check if at end */
bool eb_lexer_eof(eb_lexer *lexer);

/* Get error message */
const char *eb_lexer_error(eb_lexer *lexer);

/* Token utilities */
const char *eb_token_type_name(eb_token_type type);
bool eb_token_is_keyword(eb_token_type type);
bool eb_token_is_operator(eb_token_type type);
bool eb_token_is_literal(eb_token_type type);

/* Free token resources */
void eb_token_free(eb_token *token);

/* Keyword lookup */
eb_token_type eb_keyword_lookup(const char *str, size_t len);

#endif /* EBLITE_PARSER_LEXER_H */
