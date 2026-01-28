/*
 * EBLite - System Catalog
 *
 * Schema management for tables, columns, indexes, and constraints.
 * Stores and retrieves database metadata.
 */

#ifndef EBLITE_CATALOG_H
#define EBLITE_CATALOG_H

#include "../parser/ast.h"
#include "../core/memory.h"
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Forward declarations */
typedef struct eb_catalog eb_catalog;
typedef struct eb_table_def eb_table_def;
typedef struct eb_column_def_info eb_column_def_info;
typedef struct eb_index_def eb_index_def;
typedef struct eb_constraint_def eb_constraint_def;

/* Maximum lengths */
#define EB_MAX_NAME_LEN         128
#define EB_MAX_COLUMNS          1024
#define EB_MAX_INDEXES          64
#define EB_MAX_CONSTRAINTS      128
#define EB_MAX_TABLES           4096

/* Object IDs */
typedef uint32_t eb_oid;
#define EB_INVALID_OID          0

/* Column flags */
typedef enum eb_column_flags {
    COL_FLAG_NOT_NULL       = 0x01,
    COL_FLAG_PRIMARY_KEY    = 0x02,
    COL_FLAG_UNIQUE         = 0x04,
    COL_FLAG_AUTO_INCREMENT = 0x08,
    COL_FLAG_HAS_DEFAULT    = 0x10,
    COL_FLAG_INDEXED        = 0x20,
} eb_column_flags;

/* Index types */
typedef enum eb_index_type {
    INDEX_BTREE,            /* B+Tree index (default) */
    INDEX_HASH,             /* Hash index */
    INDEX_LSM,              /* LSM-Tree index */
    INDEX_BLOOM,            /* Bloom filter */
} eb_index_type;

/* Column definition */
struct eb_column_def_info {
    char name[EB_MAX_NAME_LEN];
    eb_oid oid;
    eb_data_type type;
    int precision;          /* For DECIMAL, VARCHAR, etc. */
    int scale;              /* For DECIMAL */
    uint32_t flags;
    int ordinal;            /* Column position (0-based) */
    int offset;             /* Byte offset in row */
    int size;               /* Fixed size or -1 for variable */

    /* Default value (if COL_FLAG_HAS_DEFAULT) */
    union {
        int64_t int_val;
        double float_val;
        char *str_val;
    } default_val;

    /* Foreign key reference */
    char fk_table[EB_MAX_NAME_LEN];
    char fk_column[EB_MAX_NAME_LEN];
};

/* Index definition */
struct eb_index_def {
    char name[EB_MAX_NAME_LEN];
    eb_oid oid;
    eb_oid table_oid;
    eb_index_type type;
    bool unique;
    bool primary;

    /* Indexed columns */
    int column_count;
    int columns[16];        /* Column ordinals */
    bool desc[16];          /* Sort direction per column */
};

/* Constraint definition */
struct eb_constraint_def {
    char name[EB_MAX_NAME_LEN];
    eb_oid oid;
    eb_constraint_type type;

    /* For CHECK constraints */
    char check_expr[256];

    /* For FOREIGN KEY */
    eb_oid ref_table_oid;
    int ref_columns[16];
    int ref_column_count;
    int columns[16];
    int column_count;
};

/* Table definition */
struct eb_table_def {
    char name[EB_MAX_NAME_LEN];
    eb_oid oid;

    /* Columns */
    eb_column_def_info *columns;
    int column_count;
    int column_capacity;

    /* Primary key columns */
    int pk_columns[16];
    int pk_column_count;

    /* Indexes */
    eb_index_def *indexes;
    int index_count;
    int index_capacity;

    /* Constraints */
    eb_constraint_def *constraints;
    int constraint_count;
    int constraint_capacity;

    /* Storage info */
    uint64_t row_count;         /* Estimated row count */
    uint64_t page_count;        /* Number of data pages */
    uint32_t avg_row_size;      /* Average row size in bytes */

    /* Schema version */
    uint64_t version;
    uint64_t created_at;
    uint64_t modified_at;
};

/* Statistics for query planning */
typedef struct eb_column_stats {
    eb_oid column_oid;
    uint64_t null_count;
    uint64_t distinct_count;
    double min_val;
    double max_val;
    double avg_val;

    /* Histogram buckets */
    int bucket_count;
    double *bucket_bounds;
    uint64_t *bucket_counts;
} eb_column_stats;

/* Catalog structure */
struct eb_catalog {
    /* Table hash table */
    eb_table_def **tables;
    int table_count;
    int table_capacity;

    /* OID sequence */
    eb_oid next_oid;

    /* Thread safety */
    pthread_rwlock_t lock;

    /* Memory */
    eb_arena *arena;

    /* Persistence */
    char *data_dir;
    bool dirty;
};

/* ============================================================================
 * Catalog API
 * ============================================================================ */

/* Create/destroy catalog */
eb_catalog *eb_catalog_create(const char *data_dir);
void eb_catalog_destroy(eb_catalog *cat);

/* Persistence */
int eb_catalog_load(eb_catalog *cat);
int eb_catalog_save(eb_catalog *cat);

/* Table operations */
eb_oid eb_catalog_create_table(eb_catalog *cat, const char *name,
                                eb_column_def_info *columns, int col_count);
int eb_catalog_drop_table(eb_catalog *cat, const char *name);
eb_table_def *eb_catalog_get_table(eb_catalog *cat, const char *name);
eb_table_def *eb_catalog_get_table_by_oid(eb_catalog *cat, eb_oid oid);
bool eb_catalog_table_exists(eb_catalog *cat, const char *name);

/* Column operations */
eb_column_def_info *eb_catalog_get_column(eb_table_def *table, const char *name);
int eb_catalog_get_column_index(eb_table_def *table, const char *name);
int eb_catalog_add_column(eb_catalog *cat, eb_table_def *table,
                          eb_column_def_info *col);
int eb_catalog_drop_column(eb_catalog *cat, eb_table_def *table,
                           const char *name);

/* Index operations */
eb_oid eb_catalog_create_index(eb_catalog *cat, const char *name,
                                eb_oid table_oid, int *columns, int col_count,
                                eb_index_type type, bool unique);
int eb_catalog_drop_index(eb_catalog *cat, const char *name);
eb_index_def *eb_catalog_get_index(eb_catalog *cat, const char *name);
eb_index_def *eb_catalog_find_index_for_columns(eb_table_def *table,
                                                 int *columns, int col_count);

/* Constraint operations */
int eb_catalog_add_constraint(eb_catalog *cat, eb_table_def *table,
                              eb_constraint_def *constraint);
int eb_catalog_drop_constraint(eb_catalog *cat, eb_table_def *table,
                               const char *name);

/* Statistics */
int eb_catalog_update_stats(eb_catalog *cat, eb_table_def *table);
eb_column_stats *eb_catalog_get_stats(eb_catalog *cat, eb_oid column_oid);

/* Schema introspection */
int eb_catalog_list_tables(eb_catalog *cat, char ***names, int *count);
int eb_catalog_list_columns(eb_table_def *table, char ***names, int *count);
int eb_catalog_list_indexes(eb_table_def *table, char ***names, int *count);

/* Utilities */
int eb_catalog_validate_table(eb_table_def *table);
void eb_catalog_print_schema(eb_catalog *cat);
char *eb_catalog_generate_ddl(eb_table_def *table);

/* Type utilities */
int eb_type_size(eb_data_type type, int precision);
const char *eb_type_name(eb_data_type type);
eb_data_type eb_type_from_name(const char *name);
bool eb_type_is_numeric(eb_data_type type);
bool eb_type_is_string(eb_data_type type);
bool eb_type_comparable(eb_data_type t1, eb_data_type t2);

/* Convert AST to catalog structures */
eb_table_def *eb_catalog_from_ast_create_table(eb_ast_node *node);
eb_index_def *eb_catalog_from_ast_create_index(eb_ast_node *node);

#endif /* EBLITE_CATALOG_H */
