/*
 * EBLite - JSON Support
 *
 * JSON parsing, validation, path queries, and indexing.
 */

#ifndef EBLITE_TYPES_JSON_H
#define EBLITE_TYPES_JSON_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Forward declarations */
typedef struct eb_json eb_json;
typedef struct eb_json_path eb_json_path;

/* JSON value types */
typedef enum eb_json_type {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT,
} eb_json_type;

/* JSON value */
struct eb_json {
    eb_json_type type;
    union {
        bool boolean;
        double number;
        struct {
            char *data;
            size_t len;
        } string;
        struct {
            eb_json **items;
            size_t count;
            size_t capacity;
        } array;
        struct {
            char **keys;
            eb_json **values;
            size_t count;
            size_t capacity;
        } object;
    } v;
};

/* JSON path element */
typedef enum eb_json_path_type {
    PATH_KEY,           /* Object key access */
    PATH_INDEX,         /* Array index access */
    PATH_WILDCARD,      /* Wildcard (*) */
    PATH_RECURSIVE,     /* Recursive descent (**) */
    PATH_FILTER,        /* Filter expression [?(...)] */
} eb_json_path_type;

typedef struct eb_json_path_elem {
    eb_json_path_type type;
    union {
        char *key;
        int index;
        char *filter_expr;
    } v;
    struct eb_json_path_elem *next;
} eb_json_path_elem;

struct eb_json_path {
    eb_json_path_elem *elements;
    int count;
};

/* Parse result */
typedef struct eb_json_result {
    eb_json *value;
    const char *error;
    int error_pos;
} eb_json_result;

/* ============================================================================
 * JSON Parsing API
 * ============================================================================ */

/* Parse JSON string */
eb_json_result eb_json_parse(const char *json, size_t len);

/* Parse with options */
typedef struct eb_json_parse_opts {
    bool allow_comments;        /* Allow // and /* comments */
    bool allow_trailing_comma;  /* Allow trailing commas */
    bool allow_single_quotes;   /* Allow 'string' */
    bool allow_unquoted_keys;   /* Allow unquoted object keys */
    int max_depth;              /* Maximum nesting depth (0 = unlimited) */
} eb_json_parse_opts;

eb_json_result eb_json_parse_opts(const char *json, size_t len,
                                   eb_json_parse_opts *opts);

/* Validate JSON without parsing */
bool eb_json_validate(const char *json, size_t len);

/* ============================================================================
 * JSON Creation API
 * ============================================================================ */

/* Create JSON values */
eb_json *eb_json_null(void);
eb_json *eb_json_bool(bool value);
eb_json *eb_json_number(double value);
eb_json *eb_json_string(const char *str, size_t len);
eb_json *eb_json_array(void);
eb_json *eb_json_object(void);

/* Clone JSON value */
eb_json *eb_json_clone(eb_json *json);

/* Free JSON value */
void eb_json_free(eb_json *json);

/* ============================================================================
 * JSON Modification API
 * ============================================================================ */

/* Array operations */
int eb_json_array_append(eb_json *array, eb_json *value);
int eb_json_array_insert(eb_json *array, int index, eb_json *value);
int eb_json_array_remove(eb_json *array, int index);
eb_json *eb_json_array_get(eb_json *array, int index);
size_t eb_json_array_length(eb_json *array);

/* Object operations */
int eb_json_object_set(eb_json *object, const char *key, eb_json *value);
int eb_json_object_remove(eb_json *object, const char *key);
eb_json *eb_json_object_get(eb_json *object, const char *key);
bool eb_json_object_has(eb_json *object, const char *key);
size_t eb_json_object_size(eb_json *object);

/* Get object keys */
char **eb_json_object_keys(eb_json *object, size_t *count);

/* ============================================================================
 * JSON Query API
 * ============================================================================ */

/* JSON path parsing */
eb_json_path *eb_json_path_parse(const char *path);
void eb_json_path_free(eb_json_path *path);

/* Query with path */
eb_json *eb_json_query(eb_json *json, const char *path);
eb_json *eb_json_query_path(eb_json *json, eb_json_path *path);

/* Query returning multiple matches */
eb_json **eb_json_query_all(eb_json *json, const char *path, size_t *count);

/* Convenience accessors */
eb_json *eb_json_get(eb_json *json, const char *key);
eb_json *eb_json_get_idx(eb_json *json, int index);

/* Extract values */
bool eb_json_get_bool(eb_json *json, bool default_val);
double eb_json_get_number(eb_json *json, double default_val);
const char *eb_json_get_string(eb_json *json, const char *default_val);
int64_t eb_json_get_int(eb_json *json, int64_t default_val);

/* ============================================================================
 * JSON Comparison API
 * ============================================================================ */

/* Compare JSON values */
int eb_json_compare(eb_json *a, eb_json *b);

/* Check equality */
bool eb_json_equals(eb_json *a, eb_json *b);

/* Check if JSON contains another JSON */
bool eb_json_contains(eb_json *container, eb_json *contained);

/* ============================================================================
 * JSON Serialization API
 * ============================================================================ */

/* Serialize to string */
char *eb_json_stringify(eb_json *json);

/* Serialize with options */
typedef struct eb_json_stringify_opts {
    bool pretty;                /* Pretty print */
    int indent;                 /* Indentation spaces (default: 2) */
    bool sort_keys;             /* Sort object keys */
    bool escape_unicode;        /* Escape non-ASCII as \uXXXX */
} eb_json_stringify_opts;

char *eb_json_stringify_opts(eb_json *json, eb_json_stringify_opts *opts);

/* Get required buffer size */
size_t eb_json_stringify_size(eb_json *json);

/* Serialize to buffer */
int eb_json_stringify_buf(eb_json *json, char *buf, size_t buf_size);

/* ============================================================================
 * JSON Binary Format API (for efficient storage)
 * ============================================================================ */

/* Encode to binary format */
uint8_t *eb_json_encode(eb_json *json, size_t *len);

/* Decode from binary format */
eb_json *eb_json_decode(const uint8_t *data, size_t len);

/* ============================================================================
 * JSON Schema Validation
 * ============================================================================ */

/* Validate against JSON Schema */
typedef struct eb_json_schema eb_json_schema;

eb_json_schema *eb_json_schema_parse(const char *schema_json);
void eb_json_schema_free(eb_json_schema *schema);
bool eb_json_schema_validate(eb_json_schema *schema, eb_json *json,
                              char **error_msg);

/* ============================================================================
 * JSON Patch (RFC 6902)
 * ============================================================================ */

/* Apply JSON Patch */
int eb_json_patch(eb_json *target, eb_json *patch);

/* Generate patch from two JSON values */
eb_json *eb_json_diff(eb_json *from, eb_json *to);

/* ============================================================================
 * JSON Merge Patch (RFC 7396)
 * ============================================================================ */

/* Apply JSON Merge Patch */
eb_json *eb_json_merge_patch(eb_json *target, eb_json *patch);

/* ============================================================================
 * Type Helpers
 * ============================================================================ */

/* Type checking */
bool eb_json_is_null(eb_json *json);
bool eb_json_is_bool(eb_json *json);
bool eb_json_is_number(eb_json *json);
bool eb_json_is_string(eb_json *json);
bool eb_json_is_array(eb_json *json);
bool eb_json_is_object(eb_json *json);
const char *eb_json_type_name(eb_json_type type);

#endif /* EBLITE_TYPES_JSON_H */
