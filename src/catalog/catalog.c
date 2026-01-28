/*
 * EBLite - System Catalog Implementation
 */

#include "catalog.h"
#include "../core/hash.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ============================================================================
 * Internal Helpers
 * ============================================================================ */

/* Hash table size for tables */
#define CATALOG_HASH_SIZE 256

/* Hash function for table names */
static uint32_t hash_name(const char *name) {
    return eb_hash_fnv1a(name, strlen(name)) % CATALOG_HASH_SIZE;
}

/* Find table slot in hash table */
static int find_table_slot(eb_catalog *cat, const char *name, bool for_insert) {
    uint32_t hash = hash_name(name);
    int start = hash;

    for (int i = 0; i < cat->table_capacity; i++) {
        int idx = (start + i) % cat->table_capacity;

        if (cat->tables[idx] == NULL) {
            return for_insert ? idx : -1;
        }

        if (strcmp(cat->tables[idx]->name, name) == 0) {
            return for_insert ? -1 : idx;
        }
    }

    return -1;
}

/* Grow table hash if needed */
static int catalog_grow_tables(eb_catalog *cat) {
    if (cat->table_count < cat->table_capacity * 3 / 4) {
        return 0;
    }

    int new_cap = cat->table_capacity * 2;
    eb_table_def **new_tables = calloc(new_cap, sizeof(eb_table_def *));
    if (!new_tables) return -1;

    /* Rehash */
    for (int i = 0; i < cat->table_capacity; i++) {
        if (cat->tables[i]) {
            uint32_t hash = hash_name(cat->tables[i]->name) % new_cap;
            while (new_tables[hash]) {
                hash = (hash + 1) % new_cap;
            }
            new_tables[hash] = cat->tables[i];
        }
    }

    free(cat->tables);
    cat->tables = new_tables;
    cat->table_capacity = new_cap;
    return 0;
}

/* ============================================================================
 * Catalog Lifecycle
 * ============================================================================ */

eb_catalog *eb_catalog_create(const char *data_dir) {
    eb_catalog *cat = calloc(1, sizeof(eb_catalog));
    if (!cat) return NULL;

    cat->table_capacity = CATALOG_HASH_SIZE;
    cat->tables = calloc(cat->table_capacity, sizeof(eb_table_def *));
    if (!cat->tables) {
        free(cat);
        return NULL;
    }

    if (data_dir) {
        cat->data_dir = strdup(data_dir);
    }

    cat->next_oid = 1000;  /* Reserve lower OIDs for system */
    pthread_rwlock_init(&cat->lock, NULL);

    return cat;
}

void eb_catalog_destroy(eb_catalog *cat) {
    if (!cat) return;

    pthread_rwlock_destroy(&cat->lock);

    /* Free all tables */
    for (int i = 0; i < cat->table_capacity; i++) {
        if (cat->tables[i]) {
            eb_table_def *t = cat->tables[i];

            /* Free columns */
            for (int j = 0; j < t->column_count; j++) {
                if ((t->columns[j].flags & COL_FLAG_HAS_DEFAULT) &&
                    eb_type_is_string(t->columns[j].type)) {
                    free(t->columns[j].default_val.str_val);
                }
            }
            free(t->columns);
            free(t->indexes);
            free(t->constraints);
            free(t);
        }
    }

    free(cat->tables);
    free(cat->data_dir);
    free(cat);
}

/* ============================================================================
 * Persistence
 * ============================================================================ */

/* Catalog file format:
 * [magic: 4] [version: 4] [table_count: 4]
 * For each table:
 *   [name_len: 2] [name: ...] [oid: 4] [col_count: 2]
 *   For each column:
 *     [name_len: 2] [name: ...] [oid: 4] [type: 2] [flags: 4] [precision: 2] [scale: 2]
 *   [index_count: 2]
 *   For each index:
 *     [name_len: 2] [name: ...] [oid: 4] [type: 1] [unique: 1] [col_count: 2] [cols: ...]
 */

#define CATALOG_MAGIC   0x45424354  /* "EBCT" */
#define CATALOG_VERSION 1

int eb_catalog_load(eb_catalog *cat) {
    if (!cat->data_dir) return -1;

    char path[512];
    snprintf(path, sizeof(path), "%s/catalog.dat", cat->data_dir);

    FILE *f = fopen(path, "rb");
    if (!f) return -1;  /* No existing catalog */

    pthread_rwlock_wrlock(&cat->lock);

    /* Read header */
    uint32_t magic, version, table_count;
    fread(&magic, 4, 1, f);
    fread(&version, 4, 1, f);
    fread(&table_count, 4, 1, f);

    if (magic != CATALOG_MAGIC || version != CATALOG_VERSION) {
        fclose(f);
        pthread_rwlock_unlock(&cat->lock);
        return -1;
    }

    /* Read tables */
    for (uint32_t i = 0; i < table_count; i++) {
        eb_table_def *table = calloc(1, sizeof(eb_table_def));

        /* Table name */
        uint16_t name_len;
        fread(&name_len, 2, 1, f);
        fread(table->name, 1, name_len, f);
        table->name[name_len] = '\0';

        fread(&table->oid, 4, 1, f);

        /* Columns */
        uint16_t col_count;
        fread(&col_count, 2, 1, f);
        table->column_count = col_count;
        table->column_capacity = col_count + 8;
        table->columns = calloc(table->column_capacity, sizeof(eb_column_def_info));

        for (int j = 0; j < col_count; j++) {
            eb_column_def_info *col = &table->columns[j];

            uint16_t cname_len;
            fread(&cname_len, 2, 1, f);
            fread(col->name, 1, cname_len, f);
            col->name[cname_len] = '\0';

            fread(&col->oid, 4, 1, f);

            uint16_t type;
            fread(&type, 2, 1, f);
            col->type = (eb_data_type)type;

            fread(&col->flags, 4, 1, f);

            uint16_t precision, scale;
            fread(&precision, 2, 1, f);
            fread(&scale, 2, 1, f);
            col->precision = precision;
            col->scale = scale;

            col->ordinal = j;
        }

        /* Indexes */
        uint16_t idx_count;
        fread(&idx_count, 2, 1, f);
        table->index_count = idx_count;
        table->index_capacity = idx_count + 4;
        table->indexes = calloc(table->index_capacity, sizeof(eb_index_def));

        for (int j = 0; j < idx_count; j++) {
            eb_index_def *idx = &table->indexes[j];

            uint16_t iname_len;
            fread(&iname_len, 2, 1, f);
            fread(idx->name, 1, iname_len, f);
            idx->name[iname_len] = '\0';

            fread(&idx->oid, 4, 1, f);
            idx->table_oid = table->oid;

            uint8_t type, unique;
            fread(&type, 1, 1, f);
            fread(&unique, 1, 1, f);
            idx->type = (eb_index_type)type;
            idx->unique = unique;

            uint16_t icol_count;
            fread(&icol_count, 2, 1, f);
            idx->column_count = icol_count;

            for (int k = 0; k < icol_count; k++) {
                uint16_t col_ord;
                fread(&col_ord, 2, 1, f);
                idx->columns[k] = col_ord;
            }
        }

        /* Add to catalog */
        int slot = find_table_slot(cat, table->name, true);
        if (slot >= 0) {
            cat->tables[slot] = table;
            cat->table_count++;

            if (table->oid >= cat->next_oid) {
                cat->next_oid = table->oid + 1;
            }
        } else {
            free(table->columns);
            free(table->indexes);
            free(table);
        }
    }

    fclose(f);
    pthread_rwlock_unlock(&cat->lock);
    return 0;
}

int eb_catalog_save(eb_catalog *cat) {
    if (!cat->data_dir) return -1;

    char path[512];
    snprintf(path, sizeof(path), "%s/catalog.dat", cat->data_dir);

    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    pthread_rwlock_rdlock(&cat->lock);

    /* Write header */
    uint32_t magic = CATALOG_MAGIC;
    uint32_t version = CATALOG_VERSION;
    uint32_t table_count = cat->table_count;

    fwrite(&magic, 4, 1, f);
    fwrite(&version, 4, 1, f);
    fwrite(&table_count, 4, 1, f);

    /* Write tables */
    for (int i = 0; i < cat->table_capacity; i++) {
        eb_table_def *table = cat->tables[i];
        if (!table) continue;

        /* Table name */
        uint16_t name_len = strlen(table->name);
        fwrite(&name_len, 2, 1, f);
        fwrite(table->name, 1, name_len, f);
        fwrite(&table->oid, 4, 1, f);

        /* Columns */
        uint16_t col_count = table->column_count;
        fwrite(&col_count, 2, 1, f);

        for (int j = 0; j < table->column_count; j++) {
            eb_column_def_info *col = &table->columns[j];

            uint16_t cname_len = strlen(col->name);
            fwrite(&cname_len, 2, 1, f);
            fwrite(col->name, 1, cname_len, f);
            fwrite(&col->oid, 4, 1, f);

            uint16_t type = col->type;
            fwrite(&type, 2, 1, f);
            fwrite(&col->flags, 4, 1, f);

            uint16_t precision = col->precision;
            uint16_t scale = col->scale;
            fwrite(&precision, 2, 1, f);
            fwrite(&scale, 2, 1, f);
        }

        /* Indexes */
        uint16_t idx_count = table->index_count;
        fwrite(&idx_count, 2, 1, f);

        for (int j = 0; j < table->index_count; j++) {
            eb_index_def *idx = &table->indexes[j];

            uint16_t iname_len = strlen(idx->name);
            fwrite(&iname_len, 2, 1, f);
            fwrite(idx->name, 1, iname_len, f);
            fwrite(&idx->oid, 4, 1, f);

            uint8_t type = idx->type;
            uint8_t unique = idx->unique;
            fwrite(&type, 1, 1, f);
            fwrite(&unique, 1, 1, f);

            uint16_t icol_count = idx->column_count;
            fwrite(&icol_count, 2, 1, f);

            for (int k = 0; k < idx->column_count; k++) {
                uint16_t col_ord = idx->columns[k];
                fwrite(&col_ord, 2, 1, f);
            }
        }
    }

    fclose(f);
    cat->dirty = false;
    pthread_rwlock_unlock(&cat->lock);
    return 0;
}

/* ============================================================================
 * Table Operations
 * ============================================================================ */

eb_oid eb_catalog_create_table(eb_catalog *cat, const char *name,
                                eb_column_def_info *columns, int col_count) {
    pthread_rwlock_wrlock(&cat->lock);

    /* Check if exists */
    if (find_table_slot(cat, name, false) >= 0) {
        pthread_rwlock_unlock(&cat->lock);
        return EB_INVALID_OID;
    }

    /* Grow if needed */
    if (catalog_grow_tables(cat) < 0) {
        pthread_rwlock_unlock(&cat->lock);
        return EB_INVALID_OID;
    }

    /* Create table */
    eb_table_def *table = calloc(1, sizeof(eb_table_def));
    if (!table) {
        pthread_rwlock_unlock(&cat->lock);
        return EB_INVALID_OID;
    }

    strncpy(table->name, name, EB_MAX_NAME_LEN - 1);
    table->oid = cat->next_oid++;

    /* Copy columns */
    table->column_capacity = col_count + 8;
    table->columns = calloc(table->column_capacity, sizeof(eb_column_def_info));
    if (!table->columns) {
        free(table);
        pthread_rwlock_unlock(&cat->lock);
        return EB_INVALID_OID;
    }

    table->column_count = col_count;
    int offset = 0;
    for (int i = 0; i < col_count; i++) {
        table->columns[i] = columns[i];
        table->columns[i].oid = cat->next_oid++;
        table->columns[i].ordinal = i;
        table->columns[i].offset = offset;
        table->columns[i].size = eb_type_size(columns[i].type, columns[i].precision);
        offset += table->columns[i].size > 0 ? table->columns[i].size : 8;

        /* Track primary key */
        if (columns[i].flags & COL_FLAG_PRIMARY_KEY) {
            table->pk_columns[table->pk_column_count++] = i;
        }
    }

    /* Initialize indexes array */
    table->index_capacity = 4;
    table->indexes = calloc(table->index_capacity, sizeof(eb_index_def));

    /* Initialize constraints array */
    table->constraint_capacity = 4;
    table->constraints = calloc(table->constraint_capacity, sizeof(eb_constraint_def));

    table->created_at = time(NULL);
    table->modified_at = table->created_at;
    table->version = 1;

    /* Insert into hash table */
    int slot = find_table_slot(cat, name, true);
    cat->tables[slot] = table;
    cat->table_count++;
    cat->dirty = true;

    eb_oid oid = table->oid;
    pthread_rwlock_unlock(&cat->lock);
    return oid;
}

int eb_catalog_drop_table(eb_catalog *cat, const char *name) {
    pthread_rwlock_wrlock(&cat->lock);

    int slot = find_table_slot(cat, name, false);
    if (slot < 0) {
        pthread_rwlock_unlock(&cat->lock);
        return -1;
    }

    eb_table_def *table = cat->tables[slot];

    /* Free resources */
    for (int i = 0; i < table->column_count; i++) {
        if ((table->columns[i].flags & COL_FLAG_HAS_DEFAULT) &&
            eb_type_is_string(table->columns[i].type)) {
            free(table->columns[i].default_val.str_val);
        }
    }
    free(table->columns);
    free(table->indexes);
    free(table->constraints);
    free(table);

    cat->tables[slot] = NULL;
    cat->table_count--;
    cat->dirty = true;

    pthread_rwlock_unlock(&cat->lock);
    return 0;
}

eb_table_def *eb_catalog_get_table(eb_catalog *cat, const char *name) {
    pthread_rwlock_rdlock(&cat->lock);

    int slot = find_table_slot(cat, name, false);
    eb_table_def *table = slot >= 0 ? cat->tables[slot] : NULL;

    pthread_rwlock_unlock(&cat->lock);
    return table;
}

eb_table_def *eb_catalog_get_table_by_oid(eb_catalog *cat, eb_oid oid) {
    pthread_rwlock_rdlock(&cat->lock);

    eb_table_def *found = NULL;
    for (int i = 0; i < cat->table_capacity && !found; i++) {
        if (cat->tables[i] && cat->tables[i]->oid == oid) {
            found = cat->tables[i];
        }
    }

    pthread_rwlock_unlock(&cat->lock);
    return found;
}

bool eb_catalog_table_exists(eb_catalog *cat, const char *name) {
    return eb_catalog_get_table(cat, name) != NULL;
}

/* ============================================================================
 * Column Operations
 * ============================================================================ */

eb_column_def_info *eb_catalog_get_column(eb_table_def *table, const char *name) {
    for (int i = 0; i < table->column_count; i++) {
        if (strcasecmp(table->columns[i].name, name) == 0) {
            return &table->columns[i];
        }
    }
    return NULL;
}

int eb_catalog_get_column_index(eb_table_def *table, const char *name) {
    for (int i = 0; i < table->column_count; i++) {
        if (strcasecmp(table->columns[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int eb_catalog_add_column(eb_catalog *cat, eb_table_def *table,
                          eb_column_def_info *col) {
    pthread_rwlock_wrlock(&cat->lock);

    /* Check capacity */
    if (table->column_count >= table->column_capacity) {
        int new_cap = table->column_capacity * 2;
        eb_column_def_info *new_cols = realloc(table->columns,
            new_cap * sizeof(eb_column_def_info));
        if (!new_cols) {
            pthread_rwlock_unlock(&cat->lock);
            return -1;
        }
        table->columns = new_cols;
        table->column_capacity = new_cap;
    }

    /* Add column */
    int idx = table->column_count++;
    table->columns[idx] = *col;
    table->columns[idx].oid = cat->next_oid++;
    table->columns[idx].ordinal = idx;

    table->modified_at = time(NULL);
    table->version++;
    cat->dirty = true;

    pthread_rwlock_unlock(&cat->lock);
    return idx;
}

int eb_catalog_drop_column(eb_catalog *cat, eb_table_def *table,
                           const char *name) {
    pthread_rwlock_wrlock(&cat->lock);

    int idx = eb_catalog_get_column_index(table, name);
    if (idx < 0) {
        pthread_rwlock_unlock(&cat->lock);
        return -1;
    }

    /* Free default value if string */
    if ((table->columns[idx].flags & COL_FLAG_HAS_DEFAULT) &&
        eb_type_is_string(table->columns[idx].type)) {
        free(table->columns[idx].default_val.str_val);
    }

    /* Shift remaining columns */
    for (int i = idx; i < table->column_count - 1; i++) {
        table->columns[i] = table->columns[i + 1];
        table->columns[i].ordinal = i;
    }
    table->column_count--;

    table->modified_at = time(NULL);
    table->version++;
    cat->dirty = true;

    pthread_rwlock_unlock(&cat->lock);
    return 0;
}

/* ============================================================================
 * Index Operations
 * ============================================================================ */

eb_oid eb_catalog_create_index(eb_catalog *cat, const char *name,
                                eb_oid table_oid, int *columns, int col_count,
                                eb_index_type type, bool unique) {
    pthread_rwlock_wrlock(&cat->lock);

    eb_table_def *table = eb_catalog_get_table_by_oid(cat, table_oid);
    if (!table) {
        pthread_rwlock_unlock(&cat->lock);
        return EB_INVALID_OID;
    }

    /* Check capacity */
    if (table->index_count >= table->index_capacity) {
        int new_cap = table->index_capacity * 2;
        eb_index_def *new_idxs = realloc(table->indexes,
            new_cap * sizeof(eb_index_def));
        if (!new_idxs) {
            pthread_rwlock_unlock(&cat->lock);
            return EB_INVALID_OID;
        }
        table->indexes = new_idxs;
        table->index_capacity = new_cap;
    }

    /* Create index */
    eb_index_def *idx = &table->indexes[table->index_count++];
    memset(idx, 0, sizeof(*idx));

    strncpy(idx->name, name, EB_MAX_NAME_LEN - 1);
    idx->oid = cat->next_oid++;
    idx->table_oid = table_oid;
    idx->type = type;
    idx->unique = unique;
    idx->column_count = col_count;

    for (int i = 0; i < col_count && i < 16; i++) {
        idx->columns[i] = columns[i];
        table->columns[columns[i]].flags |= COL_FLAG_INDEXED;
    }

    table->modified_at = time(NULL);
    cat->dirty = true;

    eb_oid oid = idx->oid;
    pthread_rwlock_unlock(&cat->lock);
    return oid;
}

int eb_catalog_drop_index(eb_catalog *cat, const char *name) {
    pthread_rwlock_wrlock(&cat->lock);

    /* Find index in any table */
    for (int i = 0; i < cat->table_capacity; i++) {
        eb_table_def *table = cat->tables[i];
        if (!table) continue;

        for (int j = 0; j < table->index_count; j++) {
            if (strcmp(table->indexes[j].name, name) == 0) {
                /* Shift remaining indexes */
                for (int k = j; k < table->index_count - 1; k++) {
                    table->indexes[k] = table->indexes[k + 1];
                }
                table->index_count--;
                table->modified_at = time(NULL);
                cat->dirty = true;

                pthread_rwlock_unlock(&cat->lock);
                return 0;
            }
        }
    }

    pthread_rwlock_unlock(&cat->lock);
    return -1;
}

eb_index_def *eb_catalog_get_index(eb_catalog *cat, const char *name) {
    pthread_rwlock_rdlock(&cat->lock);

    eb_index_def *found = NULL;
    for (int i = 0; i < cat->table_capacity && !found; i++) {
        eb_table_def *table = cat->tables[i];
        if (!table) continue;

        for (int j = 0; j < table->index_count; j++) {
            if (strcmp(table->indexes[j].name, name) == 0) {
                found = &table->indexes[j];
                break;
            }
        }
    }

    pthread_rwlock_unlock(&cat->lock);
    return found;
}

eb_index_def *eb_catalog_find_index_for_columns(eb_table_def *table,
                                                 int *columns, int col_count) {
    for (int i = 0; i < table->index_count; i++) {
        eb_index_def *idx = &table->indexes[i];

        /* Check if index covers the requested columns */
        if (idx->column_count < col_count) continue;

        bool match = true;
        for (int j = 0; j < col_count && match; j++) {
            if (idx->columns[j] != columns[j]) {
                match = false;
            }
        }

        if (match) return idx;
    }
    return NULL;
}

/* ============================================================================
 * Type Utilities
 * ============================================================================ */

int eb_type_size(eb_data_type type, int precision) {
    switch (type) {
        case TYPE_BOOLEAN:      return 1;
        case TYPE_SMALLINT:     return 2;
        case TYPE_INTEGER:      return 4;
        case TYPE_BIGINT:       return 8;
        case TYPE_REAL:         return 4;
        case TYPE_DOUBLE:       return 8;
        case TYPE_DECIMAL:      return 16;
        case TYPE_DATE:         return 4;
        case TYPE_TIME:         return 8;
        case TYPE_TIMESTAMP:
        case TYPE_DATETIME:     return 8;
        case TYPE_CHAR:         return precision > 0 ? precision : 1;
        case TYPE_VARCHAR:
        case TYPE_TEXT:
        case TYPE_BLOB:
        case TYPE_JSON:         return -1;  /* Variable length */
        default:                return 0;
    }
}

const char *eb_type_name(eb_data_type type) {
    switch (type) {
        case TYPE_INTEGER:      return "INTEGER";
        case TYPE_BIGINT:       return "BIGINT";
        case TYPE_SMALLINT:     return "SMALLINT";
        case TYPE_REAL:         return "REAL";
        case TYPE_DOUBLE:       return "DOUBLE";
        case TYPE_DECIMAL:      return "DECIMAL";
        case TYPE_TEXT:         return "TEXT";
        case TYPE_VARCHAR:      return "VARCHAR";
        case TYPE_CHAR:         return "CHAR";
        case TYPE_BLOB:         return "BLOB";
        case TYPE_BOOLEAN:      return "BOOLEAN";
        case TYPE_DATE:         return "DATE";
        case TYPE_TIME:         return "TIME";
        case TYPE_TIMESTAMP:    return "TIMESTAMP";
        case TYPE_DATETIME:     return "DATETIME";
        case TYPE_JSON:         return "JSON";
        default:                return "UNKNOWN";
    }
}

eb_data_type eb_type_from_name(const char *name) {
    if (strcasecmp(name, "INTEGER") == 0 || strcasecmp(name, "INT") == 0)
        return TYPE_INTEGER;
    if (strcasecmp(name, "BIGINT") == 0) return TYPE_BIGINT;
    if (strcasecmp(name, "SMALLINT") == 0) return TYPE_SMALLINT;
    if (strcasecmp(name, "REAL") == 0 || strcasecmp(name, "FLOAT") == 0)
        return TYPE_REAL;
    if (strcasecmp(name, "DOUBLE") == 0) return TYPE_DOUBLE;
    if (strcasecmp(name, "DECIMAL") == 0 || strcasecmp(name, "NUMERIC") == 0)
        return TYPE_DECIMAL;
    if (strcasecmp(name, "TEXT") == 0) return TYPE_TEXT;
    if (strcasecmp(name, "VARCHAR") == 0) return TYPE_VARCHAR;
    if (strcasecmp(name, "CHAR") == 0) return TYPE_CHAR;
    if (strcasecmp(name, "BLOB") == 0) return TYPE_BLOB;
    if (strcasecmp(name, "BOOLEAN") == 0 || strcasecmp(name, "BOOL") == 0)
        return TYPE_BOOLEAN;
    if (strcasecmp(name, "DATE") == 0) return TYPE_DATE;
    if (strcasecmp(name, "TIME") == 0) return TYPE_TIME;
    if (strcasecmp(name, "TIMESTAMP") == 0) return TYPE_TIMESTAMP;
    if (strcasecmp(name, "DATETIME") == 0) return TYPE_DATETIME;
    if (strcasecmp(name, "JSON") == 0) return TYPE_JSON;
    return TYPE_TEXT;
}

bool eb_type_is_numeric(eb_data_type type) {
    switch (type) {
        case TYPE_INTEGER:
        case TYPE_BIGINT:
        case TYPE_SMALLINT:
        case TYPE_REAL:
        case TYPE_DOUBLE:
        case TYPE_DECIMAL:
            return true;
        default:
            return false;
    }
}

bool eb_type_is_string(eb_data_type type) {
    switch (type) {
        case TYPE_TEXT:
        case TYPE_VARCHAR:
        case TYPE_CHAR:
            return true;
        default:
            return false;
    }
}

bool eb_type_comparable(eb_data_type t1, eb_data_type t2) {
    if (t1 == t2) return true;
    if (eb_type_is_numeric(t1) && eb_type_is_numeric(t2)) return true;
    if (eb_type_is_string(t1) && eb_type_is_string(t2)) return true;
    return false;
}

/* ============================================================================
 * AST Conversion
 * ============================================================================ */

eb_table_def *eb_catalog_from_ast_create_table(eb_ast_node *node) {
    if (!node || node->type != AST_CREATE_TABLE) return NULL;

    eb_table_def *table = calloc(1, sizeof(eb_table_def));
    if (!table) return NULL;

    strncpy(table->name, node->u.create_table.name, EB_MAX_NAME_LEN - 1);

    /* Convert columns */
    eb_ast_list *cols = node->u.create_table.columns;
    table->column_capacity = cols->count + 8;
    table->columns = calloc(table->column_capacity, sizeof(eb_column_def_info));

    for (size_t i = 0; i < cols->count; i++) {
        eb_ast_node *col_node = cols->items[i];
        if (col_node->type != AST_COLUMN_DEF) continue;

        eb_column_def_info *col = &table->columns[table->column_count++];
        strncpy(col->name, col_node->u.column_def.name, EB_MAX_NAME_LEN - 1);
        col->type = col_node->u.column_def.data_type;
        col->precision = col_node->u.column_def.precision;
        col->scale = col_node->u.column_def.scale;
        col->ordinal = i;

        /* Process constraints */
        if (col_node->u.column_def.constraints) {
            for (size_t j = 0; j < col_node->u.column_def.constraints->count; j++) {
                eb_ast_node *cons = col_node->u.column_def.constraints->items[j];
                if (cons->type != AST_CONSTRAINT) continue;

                switch (cons->u.constraint.constraint_type) {
                    case CONSTRAINT_PRIMARY_KEY:
                        col->flags |= COL_FLAG_PRIMARY_KEY | COL_FLAG_NOT_NULL;
                        table->pk_columns[table->pk_column_count++] = i;
                        break;
                    case CONSTRAINT_NOT_NULL:
                        col->flags |= COL_FLAG_NOT_NULL;
                        break;
                    case CONSTRAINT_UNIQUE:
                        col->flags |= COL_FLAG_UNIQUE;
                        break;
                    default:
                        break;
                }
            }
        }
    }

    return table;
}

/* ============================================================================
 * Schema Introspection
 * ============================================================================ */

int eb_catalog_list_tables(eb_catalog *cat, char ***names, int *count) {
    pthread_rwlock_rdlock(&cat->lock);

    *count = cat->table_count;
    *names = malloc(cat->table_count * sizeof(char *));
    if (!*names) {
        pthread_rwlock_unlock(&cat->lock);
        return -1;
    }

    int idx = 0;
    for (int i = 0; i < cat->table_capacity && idx < cat->table_count; i++) {
        if (cat->tables[i]) {
            (*names)[idx++] = strdup(cat->tables[i]->name);
        }
    }

    pthread_rwlock_unlock(&cat->lock);
    return 0;
}

void eb_catalog_print_schema(eb_catalog *cat) {
    pthread_rwlock_rdlock(&cat->lock);

    printf("=== Database Schema ===\n\n");

    for (int i = 0; i < cat->table_capacity; i++) {
        eb_table_def *table = cat->tables[i];
        if (!table) continue;

        printf("TABLE %s (oid=%u)\n", table->name, table->oid);

        for (int j = 0; j < table->column_count; j++) {
            eb_column_def_info *col = &table->columns[j];
            printf("  %s %s", col->name, eb_type_name(col->type));
            if (col->precision > 0) {
                printf("(%d", col->precision);
                if (col->scale > 0) printf(",%d", col->scale);
                printf(")");
            }
            if (col->flags & COL_FLAG_PRIMARY_KEY) printf(" PRIMARY KEY");
            if (col->flags & COL_FLAG_NOT_NULL) printf(" NOT NULL");
            if (col->flags & COL_FLAG_UNIQUE) printf(" UNIQUE");
            printf("\n");
        }

        for (int j = 0; j < table->index_count; j++) {
            eb_index_def *idx = &table->indexes[j];
            printf("  INDEX %s ON (", idx->name);
            for (int k = 0; k < idx->column_count; k++) {
                if (k > 0) printf(", ");
                printf("%s", table->columns[idx->columns[k]].name);
            }
            printf(")%s\n", idx->unique ? " UNIQUE" : "");
        }

        printf("\n");
    }

    pthread_rwlock_unlock(&cat->lock);
}

char *eb_catalog_generate_ddl(eb_table_def *table) {
    char *buf = malloc(4096);
    if (!buf) return NULL;

    int pos = 0;
    pos += snprintf(buf + pos, 4096 - pos, "CREATE TABLE %s (\n", table->name);

    for (int i = 0; i < table->column_count; i++) {
        eb_column_def_info *col = &table->columns[i];

        pos += snprintf(buf + pos, 4096 - pos, "    %s %s",
                       col->name, eb_type_name(col->type));

        if (col->precision > 0) {
            pos += snprintf(buf + pos, 4096 - pos, "(%d", col->precision);
            if (col->scale > 0) {
                pos += snprintf(buf + pos, 4096 - pos, ",%d", col->scale);
            }
            pos += snprintf(buf + pos, 4096 - pos, ")");
        }

        if (col->flags & COL_FLAG_PRIMARY_KEY) {
            pos += snprintf(buf + pos, 4096 - pos, " PRIMARY KEY");
        }
        if (col->flags & COL_FLAG_NOT_NULL && !(col->flags & COL_FLAG_PRIMARY_KEY)) {
            pos += snprintf(buf + pos, 4096 - pos, " NOT NULL");
        }
        if (col->flags & COL_FLAG_UNIQUE) {
            pos += snprintf(buf + pos, 4096 - pos, " UNIQUE");
        }

        if (i < table->column_count - 1) {
            pos += snprintf(buf + pos, 4096 - pos, ",");
        }
        pos += snprintf(buf + pos, 4096 - pos, "\n");
    }

    pos += snprintf(buf + pos, 4096 - pos, ");\n");

    return buf;
}
