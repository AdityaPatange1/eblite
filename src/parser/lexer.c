/*
 * EBLite - SQL Lexer Implementation
 */

#include "lexer.h"
#include "../core/memory.h"
#include "../core/error.h"
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

/* Keyword table */
static struct {
    const char *name;
    eb_token_type type;
} keywords[] = {
    /* DDL */
    {"CREATE", TOK_CREATE}, {"DROP", TOK_DROP}, {"ALTER", TOK_ALTER},
    {"TABLE", TOK_TABLE}, {"INDEX", TOK_INDEX}, {"VIEW", TOK_VIEW},
    {"DATABASE", TOK_DATABASE}, {"SCHEMA", TOK_SCHEMA},
    {"IF", TOK_IF}, {"EXISTS", TOK_EXISTS},
    {"CONSTRAINT", TOK_CONSTRAINT}, {"PRIMARY", TOK_PRIMARY},
    {"FOREIGN", TOK_FOREIGN}, {"KEY", TOK_KEY},
    {"REFERENCES", TOK_REFERENCES}, {"UNIQUE", TOK_UNIQUE},
    {"CHECK", TOK_CHECK}, {"DEFAULT", TOK_DEFAULT},
    {"CASCADE", TOK_CASCADE}, {"RESTRICT", TOK_RESTRICT},
    {"ON", TOK_ON},

    /* DML */
    {"SELECT", TOK_SELECT}, {"INSERT", TOK_INSERT}, {"UPDATE", TOK_UPDATE},
    {"DELETE", TOK_DELETE}, {"INTO", TOK_INTO}, {"VALUES", TOK_VALUES},
    {"SET", TOK_SET}, {"FROM", TOK_FROM}, {"WHERE", TOK_WHERE},
    {"AND", TOK_AND}, {"OR", TOK_OR}, {"NOT", TOK_NOT},
    {"IN", TOK_IN}, {"BETWEEN", TOK_BETWEEN}, {"LIKE", TOK_LIKE},
    {"ILIKE", TOK_ILIKE}, {"GLOB", TOK_GLOB}, {"REGEXP", TOK_REGEXP},
    {"ESCAPE", TOK_ESCAPE}, {"IS", TOK_IS}, {"NULL", TOK_NULL},
    {"TRUE", TOK_TRUE}, {"FALSE", TOK_FALSE},

    /* Joins */
    {"JOIN", TOK_JOIN}, {"INNER", TOK_INNER}, {"LEFT", TOK_LEFT},
    {"RIGHT", TOK_RIGHT}, {"FULL", TOK_FULL}, {"OUTER", TOK_OUTER},
    {"CROSS", TOK_CROSS}, {"NATURAL", TOK_NATURAL}, {"USING", TOK_USING},

    /* Grouping/Ordering */
    {"GROUP", TOK_GROUP}, {"BY", TOK_BY}, {"HAVING", TOK_HAVING},
    {"ORDER", TOK_ORDER}, {"ASC", TOK_ASC}, {"DESC", TOK_DESC},
    {"NULLS", TOK_NULLS}, {"FIRST", TOK_FIRST}, {"LAST", TOK_LAST},
    {"LIMIT", TOK_LIMIT}, {"OFFSET", TOK_OFFSET},
    {"FETCH", TOK_FETCH}, {"NEXT", TOK_NEXT},
    {"ROW", TOK_ROW}, {"ROWS", TOK_ROWS}, {"ONLY", TOK_ONLY},

    /* Set Operations */
    {"UNION", TOK_UNION}, {"INTERSECT", TOK_INTERSECT}, {"EXCEPT", TOK_EXCEPT},
    {"ALL", TOK_ALL}, {"DISTINCT", TOK_DISTINCT},

    /* Subqueries */
    {"ANY", TOK_ANY}, {"SOME", TOK_SOME}, {"EVERY", TOK_EVERY},

    /* Aggregate Functions */
    {"COUNT", TOK_COUNT}, {"SUM", TOK_SUM}, {"AVG", TOK_AVG},
    {"MIN", TOK_MIN}, {"MAX", TOK_MAX},

    /* Data Types */
    {"INTEGER", TOK_INTEGER_TYPE}, {"INT", TOK_INTEGER_TYPE},
    {"BIGINT", TOK_BIGINT}, {"SMALLINT", TOK_SMALLINT},
    {"REAL", TOK_REAL}, {"DOUBLE", TOK_DOUBLE}, {"FLOAT", TOK_FLOAT_TYPE},
    {"DECIMAL", TOK_DECIMAL}, {"NUMERIC", TOK_NUMERIC},
    {"TEXT", TOK_TEXT}, {"VARCHAR", TOK_VARCHAR}, {"CHAR", TOK_CHAR},
    {"BLOB", TOK_BLOB_TYPE}, {"BOOLEAN", TOK_BOOLEAN}, {"BOOL", TOK_BOOLEAN},
    {"DATE", TOK_DATE}, {"TIME", TOK_TIME}, {"TIMESTAMP", TOK_TIMESTAMP},
    {"DATETIME", TOK_DATETIME}, {"JSON", TOK_JSON},

    /* Transactions */
    {"BEGIN", TOK_BEGIN}, {"COMMIT", TOK_COMMIT}, {"ROLLBACK", TOK_ROLLBACK},
    {"SAVEPOINT", TOK_SAVEPOINT}, {"RELEASE", TOK_RELEASE},
    {"TRANSACTION", TOK_TRANSACTION}, {"WORK", TOK_WORK},
    {"ISOLATION", TOK_ISOLATION}, {"LEVEL", TOK_LEVEL},
    {"READ", TOK_READ}, {"WRITE", TOK_WRITE},
    {"COMMITTED", TOK_COMMITTED}, {"UNCOMMITTED", TOK_UNCOMMITTED},
    {"REPEATABLE", TOK_REPEATABLE}, {"SERIALIZABLE", TOK_SERIALIZABLE},

    /* Other */
    {"AS", TOK_AS}, {"CASE", TOK_CASE}, {"WHEN", TOK_WHEN},
    {"THEN", TOK_THEN}, {"ELSE", TOK_ELSE}, {"END", TOK_END},
    {"CAST", TOK_CAST}, {"COLLATE", TOK_COLLATE},
    {"EXPLAIN", TOK_EXPLAIN}, {"ANALYZE", TOK_ANALYZE},
    {"WITH", TOK_WITH}, {"RECURSIVE", TOK_RECURSIVE},
    {"RETURNING", TOK_RETURNING}, {"CONFLICT", TOK_CONFLICT},
    {"DO", TOK_DO}, {"NOTHING", TOK_NOTHING}, {"REPLACE", TOK_REPLACE},

    {NULL, TOK_EOF}
};

static const char *token_names[] = {
    [TOK_EOF] = "EOF",
    [TOK_ERROR] = "ERROR",
    [TOK_COMMENT] = "COMMENT",
    [TOK_INTEGER] = "INTEGER",
    [TOK_FLOAT] = "FLOAT",
    [TOK_STRING] = "STRING",
    [TOK_BLOB] = "BLOB",
    [TOK_IDENTIFIER] = "IDENTIFIER",
    [TOK_QUOTED_ID] = "QUOTED_ID",
    [TOK_PARAMETER] = "PARAMETER",
    [TOK_PLUS] = "+",
    [TOK_MINUS] = "-",
    [TOK_STAR] = "*",
    [TOK_SLASH] = "/",
    [TOK_PERCENT] = "%",
    [TOK_EQ] = "=",
    [TOK_NE] = "<>",
    [TOK_LT] = "<",
    [TOK_LE] = "<=",
    [TOK_GT] = ">",
    [TOK_GE] = ">=",
    [TOK_CONCAT] = "||",
    [TOK_ARROW] = "->",
    [TOK_ARROW2] = "->>",
    [TOK_LPAREN] = "(",
    [TOK_RPAREN] = ")",
    [TOK_LBRACKET] = "[",
    [TOK_RBRACKET] = "]",
    [TOK_LBRACE] = "{",
    [TOK_RBRACE] = "}",
    [TOK_COMMA] = ",",
    [TOK_SEMICOLON] = ";",
    [TOK_DOT] = ".",
    [TOK_COLON] = ":",
    [TOK_COLONCOLON] = "::",
    /* Keywords have their own names */
};

/* Helper functions */
static inline char peek(eb_lexer *lexer) {
    if (lexer->pos >= lexer->length) return '\0';
    return lexer->source[lexer->pos];
}

static inline char peek_next(eb_lexer *lexer) {
    if (lexer->pos + 1 >= lexer->length) return '\0';
    return lexer->source[lexer->pos + 1];
}

static inline char advance(eb_lexer *lexer) {
    char c = peek(lexer);
    if (c != '\0') {
        lexer->pos++;
        if (c == '\n') {
            lexer->line++;
            lexer->column = 1;
        } else {
            lexer->column++;
        }
    }
    return c;
}

static inline bool match(eb_lexer *lexer, char expected) {
    if (peek(lexer) == expected) {
        advance(lexer);
        return true;
    }
    return false;
}

static inline bool is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static inline bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

static inline bool is_alnum(char c) {
    return is_alpha(c) || is_digit(c);
}

static inline bool is_hex(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline char upper(char c) {
    if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
    return c;
}

/* ============================================================================
 * Token Creation
 * ============================================================================ */

static eb_token make_token(eb_lexer *lexer, eb_token_type type,
                           eb_token_pos start) {
    eb_token tok = {
        .type = type,
        .start = start,
        .end = {lexer->line, lexer->column, lexer->pos}
    };
    return tok;
}

static eb_token error_token(eb_lexer *lexer, const char *msg) {
    eb_token tok = {
        .type = TOK_ERROR,
        .start = {lexer->line, lexer->column, lexer->pos},
        .end = {lexer->line, lexer->column, lexer->pos}
    };
    lexer->has_error = true;
    snprintf(lexer->error_msg, sizeof(lexer->error_msg), "%s", msg);
    return tok;
}

/* ============================================================================
 * Scanning Functions
 * ============================================================================ */

void eb_lexer_skip_whitespace(eb_lexer *lexer) {
    while (true) {
        char c = peek(lexer);
        switch (c) {
        case ' ':
        case '\t':
        case '\r':
        case '\n':
            advance(lexer);
            break;
        case '-':
            if (peek_next(lexer) == '-') {
                /* Line comment */
                while (peek(lexer) != '\n' && peek(lexer) != '\0') {
                    advance(lexer);
                }
            } else {
                return;
            }
            break;
        case '/':
            if (peek_next(lexer) == '*') {
                /* Block comment */
                advance(lexer);
                advance(lexer);
                while (!(peek(lexer) == '*' && peek_next(lexer) == '/')) {
                    if (peek(lexer) == '\0') return;
                    advance(lexer);
                }
                advance(lexer);
                advance(lexer);
            } else {
                return;
            }
            break;
        default:
            return;
        }
    }
}

static eb_token scan_number(eb_lexer *lexer) {
    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    const char *num_start = lexer->source + lexer->pos;

    bool is_float = false;

    /* Integer part */
    while (is_digit(peek(lexer))) {
        advance(lexer);
    }

    /* Decimal part */
    if (peek(lexer) == '.' && is_digit(peek_next(lexer))) {
        is_float = true;
        advance(lexer);
        while (is_digit(peek(lexer))) {
            advance(lexer);
        }
    }

    /* Exponent part */
    if (peek(lexer) == 'e' || peek(lexer) == 'E') {
        is_float = true;
        advance(lexer);
        if (peek(lexer) == '+' || peek(lexer) == '-') {
            advance(lexer);
        }
        while (is_digit(peek(lexer))) {
            advance(lexer);
        }
    }

    eb_token tok = make_token(lexer, is_float ? TOK_FLOAT : TOK_INTEGER, start);

    size_t len = lexer->pos - start.offset;
    char *buf = eb_malloc(len + 1);
    memcpy(buf, num_start, len);
    buf[len] = '\0';

    if (is_float) {
        tok.value.float_val = strtod(buf, NULL);
    } else {
        tok.value.int_val = strtoll(buf, NULL, 10);
    }

    eb_free(buf);
    return tok;
}

static eb_token scan_string(eb_lexer *lexer, char quote) {
    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    advance(lexer);  /* Consume opening quote */

    size_t capacity = 64;
    size_t length = 0;
    char *str = eb_malloc(capacity);

    while (peek(lexer) != quote && peek(lexer) != '\0') {
        if (peek(lexer) == '\\') {
            advance(lexer);
            char c = advance(lexer);
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '\\': c = '\\'; break;
            case '\'': c = '\''; break;
            case '"': c = '"'; break;
            default: break;
            }
            str[length++] = c;
        } else if (peek(lexer) == quote && peek_next(lexer) == quote) {
            /* Escaped quote */
            advance(lexer);
            str[length++] = advance(lexer);
        } else {
            str[length++] = advance(lexer);
        }

        if (length >= capacity - 1) {
            capacity *= 2;
            str = eb_realloc(str, capacity);
        }
    }

    if (peek(lexer) != quote) {
        eb_free(str);
        return error_token(lexer, "Unterminated string");
    }
    advance(lexer);  /* Consume closing quote */

    str[length] = '\0';

    eb_token tok = make_token(lexer, TOK_STRING, start);
    tok.value.str_val.str = str;
    tok.value.str_val.len = length;
    tok.value.str_val.allocated = true;

    return tok;
}

static eb_token scan_identifier(eb_lexer *lexer) {
    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    const char *id_start = lexer->source + lexer->pos;

    while (is_alnum(peek(lexer)) || peek(lexer) == '$') {
        advance(lexer);
    }

    size_t len = lexer->pos - start.offset;

    /* Check for keyword */
    eb_token_type kw = eb_keyword_lookup(id_start, len);
    if (kw != TOK_IDENTIFIER) {
        return make_token(lexer, kw, start);
    }

    eb_token tok = make_token(lexer, TOK_IDENTIFIER, start);
    tok.value.str_val.str = id_start;
    tok.value.str_val.len = len;
    tok.value.str_val.allocated = false;

    return tok;
}

static eb_token scan_quoted_identifier(eb_lexer *lexer, char quote) {
    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    advance(lexer);  /* Consume opening quote */

    const char *id_start = lexer->source + lexer->pos;
    size_t length = 0;

    while (peek(lexer) != quote && peek(lexer) != '\0') {
        advance(lexer);
        length++;
    }

    if (peek(lexer) != quote) {
        return error_token(lexer, "Unterminated quoted identifier");
    }
    advance(lexer);  /* Consume closing quote */

    eb_token tok = make_token(lexer, TOK_QUOTED_ID, start);
    tok.value.str_val.str = id_start;
    tok.value.str_val.len = length;
    tok.value.str_val.allocated = false;

    return tok;
}

static eb_token scan_blob(eb_lexer *lexer) {
    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    advance(lexer);  /* Consume X */

    if (peek(lexer) != '\'') {
        return error_token(lexer, "Expected ' after X");
    }
    advance(lexer);

    const char *hex_start = lexer->source + lexer->pos;
    size_t hex_len = 0;

    while (is_hex(peek(lexer))) {
        advance(lexer);
        hex_len++;
    }

    if (peek(lexer) != '\'') {
        return error_token(lexer, "Unterminated blob literal");
    }
    advance(lexer);

    if (hex_len % 2 != 0) {
        return error_token(lexer, "Blob literal must have even length");
    }

    /* Convert hex to binary */
    size_t bin_len = hex_len / 2;
    char *bin = eb_malloc(bin_len);
    for (size_t i = 0; i < bin_len; i++) {
        char h1 = hex_start[i * 2];
        char h2 = hex_start[i * 2 + 1];
        int v1 = is_digit(h1) ? h1 - '0' : upper(h1) - 'A' + 10;
        int v2 = is_digit(h2) ? h2 - '0' : upper(h2) - 'A' + 10;
        bin[i] = (v1 << 4) | v2;
    }

    eb_token tok = make_token(lexer, TOK_BLOB, start);
    tok.value.str_val.str = bin;
    tok.value.str_val.len = bin_len;
    tok.value.str_val.allocated = true;

    return tok;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

void eb_lexer_init(eb_lexer *lexer, const char *sql, size_t len) {
    memset(lexer, 0, sizeof(eb_lexer));
    lexer->source = sql;
    lexer->length = len ? len : strlen(sql);
    lexer->line = 1;
    lexer->column = 1;
}

eb_token eb_lexer_next(eb_lexer *lexer) {
    if (lexer->has_lookahead) {
        lexer->has_lookahead = false;
        return lexer->lookahead;
    }

    eb_lexer_skip_whitespace(lexer);

    if (lexer->pos >= lexer->length) {
        return make_token(lexer, TOK_EOF,
                          (eb_token_pos){lexer->line, lexer->column, lexer->pos});
    }

    eb_token_pos start = {lexer->line, lexer->column, lexer->pos};
    char c = advance(lexer);

    /* Single character tokens */
    switch (c) {
    case '(': return make_token(lexer, TOK_LPAREN, start);
    case ')': return make_token(lexer, TOK_RPAREN, start);
    case '[': return make_token(lexer, TOK_LBRACKET, start);
    case ']': return make_token(lexer, TOK_RBRACKET, start);
    case '{': return make_token(lexer, TOK_LBRACE, start);
    case '}': return make_token(lexer, TOK_RBRACE, start);
    case ',': return make_token(lexer, TOK_COMMA, start);
    case ';': return make_token(lexer, TOK_SEMICOLON, start);
    case '.': return make_token(lexer, TOK_DOT, start);
    case '+': return make_token(lexer, TOK_PLUS, start);
    case '*': return make_token(lexer, TOK_STAR, start);
    case '/': return make_token(lexer, TOK_SLASH, start);
    case '%': return make_token(lexer, TOK_PERCENT, start);
    case '@': return make_token(lexer, TOK_AT, start);
    case '#': return make_token(lexer, TOK_HASH, start);
    case '~': return make_token(lexer, TOK_BITNOT, start);
    case '&': return make_token(lexer, TOK_BITAND, start);

    case ':':
        if (match(lexer, ':')) return make_token(lexer, TOK_COLONCOLON, start);
        return make_token(lexer, TOK_COLON, start);

    case '|':
        if (match(lexer, '|')) return make_token(lexer, TOK_CONCAT, start);
        return make_token(lexer, TOK_BITOR, start);

    case '-':
        if (match(lexer, '>')) {
            if (match(lexer, '>')) return make_token(lexer, TOK_ARROW2, start);
            return make_token(lexer, TOK_ARROW, start);
        }
        return make_token(lexer, TOK_MINUS, start);

    case '<':
        if (match(lexer, '=')) return make_token(lexer, TOK_LE, start);
        if (match(lexer, '>')) return make_token(lexer, TOK_NE, start);
        if (match(lexer, '<')) return make_token(lexer, TOK_LSHIFT, start);
        return make_token(lexer, TOK_LT, start);

    case '>':
        if (match(lexer, '=')) return make_token(lexer, TOK_GE, start);
        if (match(lexer, '>')) return make_token(lexer, TOK_RSHIFT, start);
        return make_token(lexer, TOK_GT, start);

    case '=': return make_token(lexer, TOK_EQ, start);

    case '!':
        if (match(lexer, '=')) return make_token(lexer, TOK_NE, start);
        return error_token(lexer, "Unexpected character '!'");

    case '?': {
        eb_token tok = make_token(lexer, TOK_PARAMETER, start);
        tok.value.int_val = 0;
        return tok;
    }

    case '$':
        if (is_digit(peek(lexer))) {
            const char *num_start = lexer->source + lexer->pos;
            while (is_digit(peek(lexer))) advance(lexer);
            size_t len = lexer->pos - start.offset - 1;
            char buf[32];
            memcpy(buf, num_start, len);
            buf[len] = '\0';
            eb_token tok = make_token(lexer, TOK_PARAMETER, start);
            tok.value.int_val = atoi(buf);
            return tok;
        }
        lexer->pos--;
        lexer->column--;
        return scan_identifier(lexer);

    case '\'': return scan_string(lexer, '\'');
    case '"':
        /* Could be string or quoted identifier */
        return scan_quoted_identifier(lexer, '"');
    case '`':
        return scan_quoted_identifier(lexer, '`');

    case 'x':
    case 'X':
        if (peek(lexer) == '\'') {
            lexer->pos--;
            lexer->column--;
            return scan_blob(lexer);
        }
        lexer->pos--;
        lexer->column--;
        return scan_identifier(lexer);
    }

    /* Numbers */
    if (is_digit(c)) {
        lexer->pos--;
        lexer->column--;
        return scan_number(lexer);
    }

    /* Identifiers and keywords */
    if (is_alpha(c)) {
        lexer->pos--;
        lexer->column--;
        return scan_identifier(lexer);
    }

    return error_token(lexer, "Unexpected character");
}

eb_token eb_lexer_peek(eb_lexer *lexer) {
    if (!lexer->has_lookahead) {
        lexer->lookahead = eb_lexer_next(lexer);
        lexer->has_lookahead = true;
    }
    return lexer->lookahead;
}

bool eb_lexer_match(eb_lexer *lexer, eb_token_type type) {
    if (eb_lexer_peek(lexer).type == type) {
        eb_lexer_next(lexer);
        return true;
    }
    return false;
}

bool eb_lexer_expect(eb_lexer *lexer, eb_token_type type) {
    eb_token tok = eb_lexer_next(lexer);
    if (tok.type != type) {
        snprintf(lexer->error_msg, sizeof(lexer->error_msg),
                 "Expected %s, got %s",
                 eb_token_type_name(type),
                 eb_token_type_name(tok.type));
        lexer->has_error = true;
        return false;
    }
    return true;
}

eb_token_pos eb_lexer_position(eb_lexer *lexer) {
    return (eb_token_pos){lexer->line, lexer->column, lexer->pos};
}

bool eb_lexer_eof(eb_lexer *lexer) {
    return lexer->pos >= lexer->length;
}

const char *eb_lexer_error(eb_lexer *lexer) {
    return lexer->has_error ? lexer->error_msg : NULL;
}

const char *eb_token_type_name(eb_token_type type) {
    if (type < TOK_CREATE) {
        return token_names[type] ? token_names[type] : "UNKNOWN";
    }
    for (int i = 0; keywords[i].name; i++) {
        if (keywords[i].type == type) {
            return keywords[i].name;
        }
    }
    return "UNKNOWN";
}

bool eb_token_is_keyword(eb_token_type type) {
    return type >= TOK_CREATE && type < TOK_COUNT_TYPES;
}

bool eb_token_is_operator(eb_token_type type) {
    return type >= TOK_PLUS && type <= TOK_RSHIFT;
}

bool eb_token_is_literal(eb_token_type type) {
    return type >= TOK_INTEGER && type <= TOK_PARAMETER;
}

void eb_token_free(eb_token *token) {
    if (token && token->value.str_val.allocated) {
        eb_free((void *)token->value.str_val.str);
        token->value.str_val.str = NULL;
        token->value.str_val.allocated = false;
    }
}

eb_token_type eb_keyword_lookup(const char *str, size_t len) {
    /* Simple linear search - could use perfect hash for performance */
    for (int i = 0; keywords[i].name; i++) {
        if (strlen(keywords[i].name) == len) {
            bool match = true;
            for (size_t j = 0; j < len; j++) {
                if (upper(str[j]) != keywords[i].name[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return keywords[i].type;
            }
        }
    }
    return TOK_IDENTIFIER;
}
