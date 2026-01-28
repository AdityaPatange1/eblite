/*
 * EBLite - Page Structure
 *
 * 16KB page format for database storage. All data is organized into pages.
 */

#ifndef EBLITE_STORAGE_PAGE_H
#define EBLITE_STORAGE_PAGE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Page configuration */
#define EB_PAGE_SIZE        16384       /* 16KB pages */
#define EB_PAGE_HEADER_SIZE 64          /* Page header size */
#define EB_PAGE_DATA_SIZE   (EB_PAGE_SIZE - EB_PAGE_HEADER_SIZE)

/* Page types */
typedef enum eb_page_type {
    EB_PAGE_FREE = 0,       /* Free/unused page */
    EB_PAGE_META,           /* Database metadata */
    EB_PAGE_BTREE_INTERNAL, /* B+Tree internal node */
    EB_PAGE_BTREE_LEAF,     /* B+Tree leaf node */
    EB_PAGE_DATA,           /* Heap data page */
    EB_PAGE_OVERFLOW,       /* Overflow for large records */
    EB_PAGE_LSM_MEMTABLE,   /* LSM MemTable checkpoint */
    EB_PAGE_LSM_SSTABLE,    /* LSM SSTable data */
    EB_PAGE_LSM_INDEX,      /* LSM SSTable index */
    EB_PAGE_WAL,            /* Write-ahead log page */
    EB_PAGE_FREELIST,       /* Free page list */
    EB_PAGE_CATALOG,        /* System catalog */
} eb_page_type;

/* Page ID (0 = invalid, 1 = meta, 2+ = data) */
typedef uint32_t eb_page_id;
#define EB_PAGE_INVALID     0
#define EB_PAGE_META_ID     1

/* Log Sequence Number for recovery */
typedef uint64_t eb_lsn;
#define EB_LSN_INVALID      0

/* Page header (64 bytes) */
typedef struct eb_page_header {
    uint32_t magic;         /* Magic number for validation */
    uint32_t checksum;      /* CRC32C checksum */
    eb_page_id page_id;     /* Page identifier */
    uint8_t page_type;      /* Page type */
    uint8_t flags;          /* Page flags */
    uint16_t version;       /* Page format version */
    eb_lsn lsn;             /* Log sequence number */
    uint32_t txn_id;        /* Last modifying transaction */
    uint16_t slot_count;    /* Number of slots */
    uint16_t free_start;    /* Start of free space */
    uint16_t free_end;      /* End of free space */
    uint16_t free_total;    /* Total free space */
    eb_page_id prev_page;   /* Previous page in chain */
    eb_page_id next_page;   /* Next page in chain */
    eb_page_id parent_page; /* Parent page (for B+Tree) */
    uint8_t level;          /* Level in tree (0 = leaf) */
    uint8_t reserved[11];   /* Reserved for future use */
} eb_page_header;

/* Page magic number */
#define EB_PAGE_MAGIC       0x45424C54  /* "EBLT" */

/* Page flags */
#define EB_PAGE_FLAG_DIRTY  0x01        /* Page has been modified */
#define EB_PAGE_FLAG_LEAF   0x02        /* Leaf page (B+Tree) */
#define EB_PAGE_FLAG_ROOT   0x04        /* Root page (B+Tree) */

/* Page slot (for slotted page structure) */
typedef struct eb_page_slot {
    uint16_t offset;        /* Offset from end of slots array */
    uint16_t length;        /* Length of record */
} eb_page_slot;

/* Full page structure */
typedef struct eb_page {
    eb_page_header header;
    uint8_t data[EB_PAGE_DATA_SIZE];
} eb_page;

/* Static assertions */
_Static_assert(sizeof(eb_page_header) == EB_PAGE_HEADER_SIZE,
               "Page header size mismatch");
_Static_assert(sizeof(eb_page) == EB_PAGE_SIZE,
               "Page size mismatch");

/* ============================================================================
 * Page Operations
 * ============================================================================ */

/* Initialize a new page */
void eb_page_init(eb_page *page, eb_page_id id, eb_page_type type);

/* Calculate and set page checksum */
void eb_page_set_checksum(eb_page *page);

/* Verify page checksum */
bool eb_page_verify_checksum(const eb_page *page);

/* Get available free space */
uint16_t eb_page_free_space(const eb_page *page);

/* ============================================================================
 * Slotted Page Operations
 *
 * Slotted pages store variable-length records. Records grow from the end
 * of the page toward the beginning. Slots grow from the beginning.
 *
 * Layout:
 * [Header][Slot0][Slot1]...[SlotN]...[free]...[RecordN]...[Record1][Record0]
 * ============================================================================ */

/* Get pointer to slots array */
static inline eb_page_slot *eb_page_slots(eb_page *page) {
    return (eb_page_slot *)page->data;
}

/* Get slot by index */
static inline eb_page_slot *eb_page_get_slot(eb_page *page, uint16_t slot_idx) {
    return &((eb_page_slot *)page->data)[slot_idx];
}

/* Get record pointer by slot */
static inline void *eb_page_get_record(eb_page *page, uint16_t slot_idx) {
    eb_page_slot *slot = eb_page_get_slot(page, slot_idx);
    if (slot->offset == 0 || slot->length == 0) return NULL;
    return page->data + slot->offset;
}

/* Insert record into slotted page */
int eb_page_insert_record(eb_page *page, const void *record, uint16_t length,
                          uint16_t *slot_idx);

/* Delete record from slotted page */
int eb_page_delete_record(eb_page *page, uint16_t slot_idx);

/* Update record in slotted page */
int eb_page_update_record(eb_page *page, uint16_t slot_idx,
                          const void *record, uint16_t length);

/* Compact page (defragment free space) */
void eb_page_compact(eb_page *page);

/* ============================================================================
 * Meta Page
 *
 * First page of the database file. Contains metadata and root pointers.
 * ============================================================================ */

typedef struct eb_meta_page {
    eb_page_header header;

    /* Database info */
    uint32_t db_version;
    uint32_t page_size;
    uint64_t creation_time;
    uint64_t last_checkpoint;

    /* Page counts */
    uint32_t total_pages;
    uint32_t free_page_count;
    eb_page_id free_list_head;

    /* Root pages */
    eb_page_id catalog_root;    /* System catalog B+Tree root */
    eb_page_id data_root;       /* Default data storage root */

    /* WAL info */
    eb_lsn checkpoint_lsn;
    uint64_t wal_offset;

    /* LSM info */
    uint32_t lsm_level_count;
    struct {
        uint32_t file_count;
        uint64_t total_size;
    } lsm_levels[8];

    /* Reserved */
    uint8_t reserved[EB_PAGE_DATA_SIZE - 200];
} eb_meta_page;

/* Initialize meta page */
void eb_meta_page_init(eb_meta_page *meta);

/* Validate meta page */
bool eb_meta_page_validate(const eb_meta_page *meta);

/* ============================================================================
 * Page File Operations
 * ============================================================================ */

/* Page file handle */
typedef struct eb_page_file eb_page_file;

/* Open or create page file */
eb_page_file *eb_page_file_open(const char *path, bool create);

/* Close page file */
void eb_page_file_close(eb_page_file *pf);

/* Read page from file */
int eb_page_file_read(eb_page_file *pf, eb_page_id id, eb_page *page);

/* Write page to file */
int eb_page_file_write(eb_page_file *pf, eb_page_id id, const eb_page *page);

/* Sync file to disk */
int eb_page_file_sync(eb_page_file *pf);

/* Allocate new page */
eb_page_id eb_page_file_alloc(eb_page_file *pf);

/* Free page */
int eb_page_file_free(eb_page_file *pf, eb_page_id id);

/* Get total page count */
uint32_t eb_page_file_page_count(eb_page_file *pf);

/* Get file size */
uint64_t eb_page_file_size(eb_page_file *pf);

#endif /* EBLITE_STORAGE_PAGE_H */
