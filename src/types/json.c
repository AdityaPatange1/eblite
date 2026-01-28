/*
 * EBLite - JSON Implementation
 */

#include "json.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>

/* ============================================================================
 * JSON Creation
 * ============================================================================ */

eb_json *eb_json_null(void) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (json) json->type = JSON_NULL;
    return json;
}

eb_json *eb_json_bool(bool value) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (json) {
        json->type = JSON_BOOL;
        json->v.boolean = value;
    }
    return json;
}

eb_json *eb_json_number(double value) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (json) {
        json->type = JSON_NUMBER;
        json->v.number = value;
    }
    return json;
}

eb_json *eb_json_string(const char *str, size_t len) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (!json) return NULL;

    json->type = JSON_STRING;
    json->v.string.data = malloc(len + 1);
    if (!json->v.string.data) {
        free(json);
        return NULL;
    }
    memcpy(json->v.string.data, str, len);
    json->v.string.data[len] = '\0';
    json->v.string.len = len;
    return json;
}

eb_json *eb_json_array(void) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (json) {
        json->type = JSON_ARRAY;
        json->v.array.capacity = 8;
        json->v.array.items = calloc(json->v.array.capacity, sizeof(eb_json *));
        if (!json->v.array.items) {
            free(json);
            return NULL;
        }
    }
    return json;
}

eb_json *eb_json_object(void) {
    eb_json *json = calloc(1, sizeof(eb_json));
    if (json) {
        json->type = JSON_OBJECT;
        json->v.object.capacity = 8;
        json->v.object.keys = calloc(json->v.object.capacity, sizeof(char *));
        json->v.object.values = calloc(json->v.object.capacity, sizeof(eb_json *));
        if (!json->v.object.keys || !json->v.object.values) {
            free(json->v.object.keys);
            free(json->v.object.values);
            free(json);
            return NULL;
        }
    }
    return json;
}

eb_json *eb_json_clone(eb_json *json) {
    if (!json) return NULL;

    switch (json->type) {
        case JSON_NULL:
            return eb_json_null();
        case JSON_BOOL:
            return eb_json_bool(json->v.boolean);
        case JSON_NUMBER:
            return eb_json_number(json->v.number);
        case JSON_STRING:
            return eb_json_string(json->v.string.data, json->v.string.len);
        case JSON_ARRAY: {
            eb_json *arr = eb_json_array();
            if (!arr) return NULL;
            for (size_t i = 0; i < json->v.array.count; i++) {
                eb_json *item = eb_json_clone(json->v.array.items[i]);
                if (!item || eb_json_array_append(arr, item) != 0) {
                    eb_json_free(arr);
                    eb_json_free(item);
                    return NULL;
                }
            }
            return arr;
        }
        case JSON_OBJECT: {
            eb_json *obj = eb_json_object();
            if (!obj) return NULL;
            for (size_t i = 0; i < json->v.object.count; i++) {
                eb_json *val = eb_json_clone(json->v.object.values[i]);
                if (!val || eb_json_object_set(obj, json->v.object.keys[i], val) != 0) {
                    eb_json_free(obj);
                    eb_json_free(val);
                    return NULL;
                }
            }
            return obj;
        }
    }
    return NULL;
}

void eb_json_free(eb_json *json) {
    if (!json) return;

    switch (json->type) {
        case JSON_STRING:
            free(json->v.string.data);
            break;
        case JSON_ARRAY:
            for (size_t i = 0; i < json->v.array.count; i++) {
                eb_json_free(json->v.array.items[i]);
            }
            free(json->v.array.items);
            break;
        case JSON_OBJECT:
            for (size_t i = 0; i < json->v.object.count; i++) {
                free(json->v.object.keys[i]);
                eb_json_free(json->v.object.values[i]);
            }
            free(json->v.object.keys);
            free(json->v.object.values);
            break;
        default:
            break;
    }
    free(json);
}

/* ============================================================================
 * Array Operations
 * ============================================================================ */

int eb_json_array_append(eb_json *array, eb_json *value) {
    if (!array || array->type != JSON_ARRAY || !value) return -1;

    if (array->v.array.count >= array->v.array.capacity) {
        size_t new_cap = array->v.array.capacity * 2;
        eb_json **new_items = realloc(array->v.array.items,
                                      new_cap * sizeof(eb_json *));
        if (!new_items) return -1;
        array->v.array.items = new_items;
        array->v.array.capacity = new_cap;
    }

    array->v.array.items[array->v.array.count++] = value;
    return 0;
}

int eb_json_array_insert(eb_json *array, int index, eb_json *value) {
    if (!array || array->type != JSON_ARRAY || !value) return -1;
    if (index < 0 || (size_t)index > array->v.array.count) return -1;

    if (array->v.array.count >= array->v.array.capacity) {
        size_t new_cap = array->v.array.capacity * 2;
        eb_json **new_items = realloc(array->v.array.items,
                                      new_cap * sizeof(eb_json *));
        if (!new_items) return -1;
        array->v.array.items = new_items;
        array->v.array.capacity = new_cap;
    }

    /* Shift elements */
    for (size_t i = array->v.array.count; i > (size_t)index; i--) {
        array->v.array.items[i] = array->v.array.items[i - 1];
    }

    array->v.array.items[index] = value;
    array->v.array.count++;
    return 0;
}

int eb_json_array_remove(eb_json *array, int index) {
    if (!array || array->type != JSON_ARRAY) return -1;
    if (index < 0 || (size_t)index >= array->v.array.count) return -1;

    eb_json_free(array->v.array.items[index]);

    /* Shift elements */
    for (size_t i = index; i < array->v.array.count - 1; i++) {
        array->v.array.items[i] = array->v.array.items[i + 1];
    }
    array->v.array.count--;
    return 0;
}

eb_json *eb_json_array_get(eb_json *array, int index) {
    if (!array || array->type != JSON_ARRAY) return NULL;
    if (index < 0 || (size_t)index >= array->v.array.count) return NULL;
    return array->v.array.items[index];
}

size_t eb_json_array_length(eb_json *array) {
    if (!array || array->type != JSON_ARRAY) return 0;
    return array->v.array.count;
}

/* ============================================================================
 * Object Operations
 * ============================================================================ */

int eb_json_object_set(eb_json *object, const char *key, eb_json *value) {
    if (!object || object->type != JSON_OBJECT || !key || !value) return -1;

    /* Check if key exists */
    for (size_t i = 0; i < object->v.object.count; i++) {
        if (strcmp(object->v.object.keys[i], key) == 0) {
            eb_json_free(object->v.object.values[i]);
            object->v.object.values[i] = value;
            return 0;
        }
    }

    /* Add new key */
    if (object->v.object.count >= object->v.object.capacity) {
        size_t new_cap = object->v.object.capacity * 2;
        char **new_keys = realloc(object->v.object.keys, new_cap * sizeof(char *));
        eb_json **new_values = realloc(object->v.object.values,
                                       new_cap * sizeof(eb_json *));
        if (!new_keys || !new_values) {
            free(new_keys);
            free(new_values);
            return -1;
        }
        object->v.object.keys = new_keys;
        object->v.object.values = new_values;
        object->v.object.capacity = new_cap;
    }

    object->v.object.keys[object->v.object.count] = strdup(key);
    object->v.object.values[object->v.object.count] = value;
    object->v.object.count++;
    return 0;
}

int eb_json_object_remove(eb_json *object, const char *key) {
    if (!object || object->type != JSON_OBJECT || !key) return -1;

    for (size_t i = 0; i < object->v.object.count; i++) {
        if (strcmp(object->v.object.keys[i], key) == 0) {
            free(object->v.object.keys[i]);
            eb_json_free(object->v.object.values[i]);

            /* Shift elements */
            for (size_t j = i; j < object->v.object.count - 1; j++) {
                object->v.object.keys[j] = object->v.object.keys[j + 1];
                object->v.object.values[j] = object->v.object.values[j + 1];
            }
            object->v.object.count--;
            return 0;
        }
    }
    return -1;
}

eb_json *eb_json_object_get(eb_json *object, const char *key) {
    if (!object || object->type != JSON_OBJECT || !key) return NULL;

    for (size_t i = 0; i < object->v.object.count; i++) {
        if (strcmp(object->v.object.keys[i], key) == 0) {
            return object->v.object.values[i];
        }
    }
    return NULL;
}

bool eb_json_object_has(eb_json *object, const char *key) {
    return eb_json_object_get(object, key) != NULL;
}

size_t eb_json_object_size(eb_json *object) {
    if (!object || object->type != JSON_OBJECT) return 0;
    return object->v.object.count;
}

char **eb_json_object_keys(eb_json *object, size_t *count) {
    if (!object || object->type != JSON_OBJECT) {
        if (count) *count = 0;
        return NULL;
    }

    char **keys = malloc(object->v.object.count * sizeof(char *));
    if (!keys) {
        if (count) *count = 0;
        return NULL;
    }

    for (size_t i = 0; i < object->v.object.count; i++) {
        keys[i] = strdup(object->v.object.keys[i]);
    }

    if (count) *count = object->v.object.count;
    return keys;
}

/* ============================================================================
 * JSON Parsing
 * ============================================================================ */

typedef struct {
    const char *json;
    size_t len;
    size_t pos;
    const char *error;
} json_parser;

static void skip_whitespace(json_parser *p) {
    while (p->pos < p->len) {
        char c = p->json[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static eb_json *parse_value(json_parser *p);

static eb_json *parse_string(json_parser *p) {
    if (p->json[p->pos] != '"') {
        p->error = "Expected '\"'";
        return NULL;
    }
    p->pos++;  /* Skip opening quote */

    size_t start = p->pos;
    char *buf = malloc(p->len - p->pos + 1);
    size_t buf_pos = 0;

    while (p->pos < p->len) {
        char c = p->json[p->pos];

        if (c == '"') {
            p->pos++;  /* Skip closing quote */
            buf[buf_pos] = '\0';
            eb_json *str = eb_json_string(buf, buf_pos);
            free(buf);
            return str;
        }

        if (c == '\\') {
            p->pos++;
            if (p->pos >= p->len) {
                p->error = "Unterminated string";
                free(buf);
                return NULL;
            }
            c = p->json[p->pos];
            switch (c) {
                case '"': buf[buf_pos++] = '"'; break;
                case '\\': buf[buf_pos++] = '\\'; break;
                case '/': buf[buf_pos++] = '/'; break;
                case 'b': buf[buf_pos++] = '\b'; break;
                case 'f': buf[buf_pos++] = '\f'; break;
                case 'n': buf[buf_pos++] = '\n'; break;
                case 'r': buf[buf_pos++] = '\r'; break;
                case 't': buf[buf_pos++] = '\t'; break;
                case 'u':
                    /* Unicode escape - simplified */
                    if (p->pos + 4 >= p->len) {
                        p->error = "Invalid unicode escape";
                        free(buf);
                        return NULL;
                    }
                    /* Just copy as-is for now */
                    buf[buf_pos++] = '\\';
                    buf[buf_pos++] = 'u';
                    break;
                default:
                    p->error = "Invalid escape sequence";
                    free(buf);
                    return NULL;
            }
        } else {
            buf[buf_pos++] = c;
        }
        p->pos++;
    }

    p->error = "Unterminated string";
    free(buf);
    return NULL;
}

static eb_json *parse_number(json_parser *p) {
    size_t start = p->pos;

    /* Optional minus */
    if (p->json[p->pos] == '-') p->pos++;

    /* Integer part */
    if (p->pos >= p->len || !isdigit(p->json[p->pos])) {
        p->error = "Invalid number";
        return NULL;
    }

    if (p->json[p->pos] == '0') {
        p->pos++;
    } else {
        while (p->pos < p->len && isdigit(p->json[p->pos])) {
            p->pos++;
        }
    }

    /* Fractional part */
    if (p->pos < p->len && p->json[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || !isdigit(p->json[p->pos])) {
            p->error = "Invalid number";
            return NULL;
        }
        while (p->pos < p->len && isdigit(p->json[p->pos])) {
            p->pos++;
        }
    }

    /* Exponent */
    if (p->pos < p->len && (p->json[p->pos] == 'e' || p->json[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->json[p->pos] == '+' || p->json[p->pos] == '-')) {
            p->pos++;
        }
        if (p->pos >= p->len || !isdigit(p->json[p->pos])) {
            p->error = "Invalid number";
            return NULL;
        }
        while (p->pos < p->len && isdigit(p->json[p->pos])) {
            p->pos++;
        }
    }

    char *num_str = malloc(p->pos - start + 1);
    memcpy(num_str, p->json + start, p->pos - start);
    num_str[p->pos - start] = '\0';

    double value = atof(num_str);
    free(num_str);

    return eb_json_number(value);
}

static eb_json *parse_array(json_parser *p) {
    if (p->json[p->pos] != '[') {
        p->error = "Expected '['";
        return NULL;
    }
    p->pos++;

    eb_json *arr = eb_json_array();
    if (!arr) return NULL;

    skip_whitespace(p);

    if (p->pos < p->len && p->json[p->pos] == ']') {
        p->pos++;
        return arr;
    }

    while (true) {
        skip_whitespace(p);

        eb_json *value = parse_value(p);
        if (!value) {
            eb_json_free(arr);
            return NULL;
        }

        eb_json_array_append(arr, value);

        skip_whitespace(p);

        if (p->pos >= p->len) {
            p->error = "Unterminated array";
            eb_json_free(arr);
            return NULL;
        }

        if (p->json[p->pos] == ']') {
            p->pos++;
            return arr;
        }

        if (p->json[p->pos] != ',') {
            p->error = "Expected ',' or ']'";
            eb_json_free(arr);
            return NULL;
        }
        p->pos++;
    }
}

static eb_json *parse_object(json_parser *p) {
    if (p->json[p->pos] != '{') {
        p->error = "Expected '{'";
        return NULL;
    }
    p->pos++;

    eb_json *obj = eb_json_object();
    if (!obj) return NULL;

    skip_whitespace(p);

    if (p->pos < p->len && p->json[p->pos] == '}') {
        p->pos++;
        return obj;
    }

    while (true) {
        skip_whitespace(p);

        /* Parse key */
        eb_json *key_json = parse_string(p);
        if (!key_json) {
            eb_json_free(obj);
            return NULL;
        }
        char *key = strdup(key_json->v.string.data);
        eb_json_free(key_json);

        skip_whitespace(p);

        if (p->pos >= p->len || p->json[p->pos] != ':') {
            p->error = "Expected ':'";
            free(key);
            eb_json_free(obj);
            return NULL;
        }
        p->pos++;

        skip_whitespace(p);

        eb_json *value = parse_value(p);
        if (!value) {
            free(key);
            eb_json_free(obj);
            return NULL;
        }

        eb_json_object_set(obj, key, value);
        free(key);

        skip_whitespace(p);

        if (p->pos >= p->len) {
            p->error = "Unterminated object";
            eb_json_free(obj);
            return NULL;
        }

        if (p->json[p->pos] == '}') {
            p->pos++;
            return obj;
        }

        if (p->json[p->pos] != ',') {
            p->error = "Expected ',' or '}'";
            eb_json_free(obj);
            return NULL;
        }
        p->pos++;
    }
}

static eb_json *parse_value(json_parser *p) {
    skip_whitespace(p);

    if (p->pos >= p->len) {
        p->error = "Unexpected end of input";
        return NULL;
    }

    char c = p->json[p->pos];

    if (c == 'n') {
        if (p->pos + 4 <= p->len && strncmp(p->json + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return eb_json_null();
        }
    }

    if (c == 't') {
        if (p->pos + 4 <= p->len && strncmp(p->json + p->pos, "true", 4) == 0) {
            p->pos += 4;
            return eb_json_bool(true);
        }
    }

    if (c == 'f') {
        if (p->pos + 5 <= p->len && strncmp(p->json + p->pos, "false", 5) == 0) {
            p->pos += 5;
            return eb_json_bool(false);
        }
    }

    if (c == '"') {
        return parse_string(p);
    }

    if (c == '[') {
        return parse_array(p);
    }

    if (c == '{') {
        return parse_object(p);
    }

    if (c == '-' || isdigit(c)) {
        return parse_number(p);
    }

    p->error = "Unexpected character";
    return NULL;
}

eb_json_result eb_json_parse(const char *json, size_t len) {
    eb_json_result result = {0};

    if (!json || len == 0) {
        result.error = "Empty input";
        return result;
    }

    json_parser p = {
        .json = json,
        .len = len,
        .pos = 0,
    };

    result.value = parse_value(&p);

    if (!result.value) {
        result.error = p.error ? p.error : "Parse error";
        result.error_pos = p.pos;
    }

    return result;
}

bool eb_json_validate(const char *json, size_t len) {
    eb_json_result result = eb_json_parse(json, len);
    if (result.value) {
        eb_json_free(result.value);
        return true;
    }
    return false;
}

/* ============================================================================
 * JSON Serialization
 * ============================================================================ */

static int stringify_value(eb_json *json, char *buf, size_t buf_size,
                           size_t *written);

static int stringify_string(const char *str, size_t len, char *buf,
                            size_t buf_size, size_t *written) {
    size_t pos = 0;

    if (pos < buf_size) buf[pos] = '"';
    pos++;

    for (size_t i = 0; i < len; i++) {
        char c = str[i];
        char escape = 0;

        switch (c) {
            case '"': escape = '"'; break;
            case '\\': escape = '\\'; break;
            case '\b': escape = 'b'; break;
            case '\f': escape = 'f'; break;
            case '\n': escape = 'n'; break;
            case '\r': escape = 'r'; break;
            case '\t': escape = 't'; break;
        }

        if (escape) {
            if (pos < buf_size) buf[pos] = '\\';
            pos++;
            if (pos < buf_size) buf[pos] = escape;
            pos++;
        } else {
            if (pos < buf_size) buf[pos] = c;
            pos++;
        }
    }

    if (pos < buf_size) buf[pos] = '"';
    pos++;

    *written = pos;
    return 0;
}

static int stringify_value(eb_json *json, char *buf, size_t buf_size,
                           size_t *written) {
    size_t pos = 0;

    switch (json->type) {
        case JSON_NULL:
            pos = snprintf(buf, buf_size, "null");
            break;

        case JSON_BOOL:
            pos = snprintf(buf, buf_size, "%s", json->v.boolean ? "true" : "false");
            break;

        case JSON_NUMBER:
            if (floor(json->v.number) == json->v.number &&
                json->v.number >= -9007199254740992.0 &&
                json->v.number <= 9007199254740992.0) {
                pos = snprintf(buf, buf_size, "%.0f", json->v.number);
            } else {
                pos = snprintf(buf, buf_size, "%g", json->v.number);
            }
            break;

        case JSON_STRING:
            stringify_string(json->v.string.data, json->v.string.len,
                           buf, buf_size, &pos);
            break;

        case JSON_ARRAY: {
            if (pos < buf_size) buf[pos] = '[';
            pos++;

            for (size_t i = 0; i < json->v.array.count; i++) {
                if (i > 0) {
                    if (pos < buf_size) buf[pos] = ',';
                    pos++;
                }

                size_t item_len;
                stringify_value(json->v.array.items[i],
                              buf ? buf + pos : NULL,
                              buf_size > pos ? buf_size - pos : 0,
                              &item_len);
                pos += item_len;
            }

            if (pos < buf_size) buf[pos] = ']';
            pos++;
            break;
        }

        case JSON_OBJECT: {
            if (pos < buf_size) buf[pos] = '{';
            pos++;

            for (size_t i = 0; i < json->v.object.count; i++) {
                if (i > 0) {
                    if (pos < buf_size) buf[pos] = ',';
                    pos++;
                }

                size_t key_len;
                stringify_string(json->v.object.keys[i],
                               strlen(json->v.object.keys[i]),
                               buf ? buf + pos : NULL,
                               buf_size > pos ? buf_size - pos : 0,
                               &key_len);
                pos += key_len;

                if (pos < buf_size) buf[pos] = ':';
                pos++;

                size_t val_len;
                stringify_value(json->v.object.values[i],
                              buf ? buf + pos : NULL,
                              buf_size > pos ? buf_size - pos : 0,
                              &val_len);
                pos += val_len;
            }

            if (pos < buf_size) buf[pos] = '}';
            pos++;
            break;
        }
    }

    *written = pos;
    return 0;
}

char *eb_json_stringify(eb_json *json) {
    if (!json) return NULL;

    /* First pass: calculate size */
    size_t size;
    stringify_value(json, NULL, 0, &size);

    /* Allocate buffer */
    char *buf = malloc(size + 1);
    if (!buf) return NULL;

    /* Second pass: write */
    stringify_value(json, buf, size + 1, &size);
    buf[size] = '\0';

    return buf;
}

/* ============================================================================
 * JSON Query
 * ============================================================================ */

eb_json *eb_json_get(eb_json *json, const char *key) {
    if (!json || json->type != JSON_OBJECT) return NULL;
    return eb_json_object_get(json, key);
}

eb_json *eb_json_get_idx(eb_json *json, int index) {
    if (!json || json->type != JSON_ARRAY) return NULL;
    return eb_json_array_get(json, index);
}

eb_json *eb_json_query(eb_json *json, const char *path) {
    if (!json || !path) return NULL;

    eb_json *current = json;
    const char *p = path;

    /* Skip leading $ if present */
    if (*p == '$') p++;
    if (*p == '.') p++;

    char key[256];
    while (*p && current) {
        if (*p == '[') {
            /* Array index */
            p++;
            int index = 0;
            while (*p && *p != ']') {
                if (isdigit(*p)) {
                    index = index * 10 + (*p - '0');
                }
                p++;
            }
            if (*p == ']') p++;
            current = eb_json_array_get(current, index);
        } else {
            /* Object key */
            size_t i = 0;
            while (*p && *p != '.' && *p != '[' && i < sizeof(key) - 1) {
                key[i++] = *p++;
            }
            key[i] = '\0';
            if (i > 0) {
                current = eb_json_object_get(current, key);
            }
        }

        if (*p == '.') p++;
    }

    return current;
}

/* ============================================================================
 * Value Extraction
 * ============================================================================ */

bool eb_json_get_bool(eb_json *json, bool default_val) {
    if (!json || json->type != JSON_BOOL) return default_val;
    return json->v.boolean;
}

double eb_json_get_number(eb_json *json, double default_val) {
    if (!json || json->type != JSON_NUMBER) return default_val;
    return json->v.number;
}

const char *eb_json_get_string(eb_json *json, const char *default_val) {
    if (!json || json->type != JSON_STRING) return default_val;
    return json->v.string.data;
}

int64_t eb_json_get_int(eb_json *json, int64_t default_val) {
    if (!json || json->type != JSON_NUMBER) return default_val;
    return (int64_t)json->v.number;
}

/* ============================================================================
 * Type Checking
 * ============================================================================ */

bool eb_json_is_null(eb_json *json) {
    return json && json->type == JSON_NULL;
}

bool eb_json_is_bool(eb_json *json) {
    return json && json->type == JSON_BOOL;
}

bool eb_json_is_number(eb_json *json) {
    return json && json->type == JSON_NUMBER;
}

bool eb_json_is_string(eb_json *json) {
    return json && json->type == JSON_STRING;
}

bool eb_json_is_array(eb_json *json) {
    return json && json->type == JSON_ARRAY;
}

bool eb_json_is_object(eb_json *json) {
    return json && json->type == JSON_OBJECT;
}

const char *eb_json_type_name(eb_json_type type) {
    switch (type) {
        case JSON_NULL: return "null";
        case JSON_BOOL: return "boolean";
        case JSON_NUMBER: return "number";
        case JSON_STRING: return "string";
        case JSON_ARRAY: return "array";
        case JSON_OBJECT: return "object";
        default: return "unknown";
    }
}

/* ============================================================================
 * Comparison
 * ============================================================================ */

int eb_json_compare(eb_json *a, eb_json *b) {
    if (!a && !b) return 0;
    if (!a) return -1;
    if (!b) return 1;

    if (a->type != b->type) {
        return (int)a->type - (int)b->type;
    }

    switch (a->type) {
        case JSON_NULL:
            return 0;
        case JSON_BOOL:
            return (int)a->v.boolean - (int)b->v.boolean;
        case JSON_NUMBER:
            if (a->v.number < b->v.number) return -1;
            if (a->v.number > b->v.number) return 1;
            return 0;
        case JSON_STRING:
            return strcmp(a->v.string.data, b->v.string.data);
        case JSON_ARRAY:
            if (a->v.array.count != b->v.array.count) {
                return (int)a->v.array.count - (int)b->v.array.count;
            }
            for (size_t i = 0; i < a->v.array.count; i++) {
                int cmp = eb_json_compare(a->v.array.items[i], b->v.array.items[i]);
                if (cmp != 0) return cmp;
            }
            return 0;
        case JSON_OBJECT:
            if (a->v.object.count != b->v.object.count) {
                return (int)a->v.object.count - (int)b->v.object.count;
            }
            /* Objects are equal if they have same keys with same values */
            for (size_t i = 0; i < a->v.object.count; i++) {
                eb_json *val_b = eb_json_object_get(b, a->v.object.keys[i]);
                if (!val_b) return 1;
                int cmp = eb_json_compare(a->v.object.values[i], val_b);
                if (cmp != 0) return cmp;
            }
            return 0;
    }

    return 0;
}

bool eb_json_equals(eb_json *a, eb_json *b) {
    return eb_json_compare(a, b) == 0;
}

bool eb_json_contains(eb_json *container, eb_json *contained) {
    if (!container || !contained) return false;

    if (container->type != contained->type) {
        /* Check if contained is a scalar that exists in container */
        if (container->type == JSON_ARRAY) {
            for (size_t i = 0; i < container->v.array.count; i++) {
                if (eb_json_equals(container->v.array.items[i], contained)) {
                    return true;
                }
            }
        }
        return false;
    }

    switch (container->type) {
        case JSON_ARRAY:
            /* All elements of contained must be in container */
            for (size_t i = 0; i < contained->v.array.count; i++) {
                bool found = false;
                for (size_t j = 0; j < container->v.array.count; j++) {
                    if (eb_json_contains(container->v.array.items[j],
                                         contained->v.array.items[i])) {
                        found = true;
                        break;
                    }
                }
                if (!found) return false;
            }
            return true;

        case JSON_OBJECT:
            /* All keys in contained must exist with matching values */
            for (size_t i = 0; i < contained->v.object.count; i++) {
                eb_json *val = eb_json_object_get(container,
                                                   contained->v.object.keys[i]);
                if (!val) return false;
                if (!eb_json_contains(val, contained->v.object.values[i])) {
                    return false;
                }
            }
            return true;

        default:
            return eb_json_equals(container, contained);
    }
}
