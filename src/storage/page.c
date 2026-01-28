/*
 * EBLite - Page Structure Implementation
 */

#include "page.h"
#include "../core/memory.h"
#include "../core/error.h"
#include "../core/hash.h"
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>

/* ============================================================================
 * Page Operations
 * ============================================================================ */

void eb_page_init(eb_page *page, eb_page_id id, eb_page_type type) {
    memset(page, 0, sizeof(eb_page));

    page->header.magic = EB_PAGE_MAGIC;
    page->header.page_id = id;
    page->header.page_type = type;
    page->header.version = 1;
    page->header.lsn = EB_LSN_INVALID;

    /* Initialize slotted page structure */
    page->header.slot_count = 0;
    page->header.free_start = 0;  /* After header, before any slots */
    page->header.free_end = EB_PAGE_DATA_SIZE;
    page->header.free_total = EB_PAGE_DATA_SIZE;
}

void eb_page_set_checksum(eb_page *page) {
    page->header.checksum = 0;

    /* Calculate CRC32C of entire page except checksum field */
    uint32_t crc = 0;

    /* Hash header (skip checksum field at offset 4) */
    crc = eb_crc32c_update(crc, &page->header.magic, 4);
    crc = eb_crc32c_update(crc, &page->header.page_id,
                           sizeof(eb_page_header) - 8);
    /* Hash data */
    crc = eb_crc32c_update(crc, page->data, EB_PAGE_DATA_SIZE);

    page->header.checksum = crc ^ 0xFFFFFFFF;
}

bool eb_page_verify_checksum(const eb_page *page) {
    uint32_t stored = page->header.checksum;

    /* Create temporary copy with checksum zeroed */
    uint32_t crc = 0;
    crc = eb_crc32c_update(crc, &page->header.magic, 4);
    crc = eb_crc32c_update(crc, &page->header.page_id,
                           sizeof(eb_page_header) - 8);
    crc = eb_crc32c_update(crc, page->data, EB_PAGE_DATA_SIZE);
    crc ^= 0xFFFFFFFF;

    return stored == crc;
}

uint16_t eb_page_free_space(const eb_page *page) {
    return page->header.free_total;
}

/* ============================================================================
 * Slotted Page Operations
 * ============================================================================ */

int eb_page_insert_record(eb_page *page, const void *record, uint16_t length,
                          uint16_t *slot_idx) {
    if (!page || !record || length == 0) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    /* Calculate space needed */
    uint16_t slot_size = sizeof(eb_page_slot);
    uint16_t total_needed = slot_size + length;

    if (total_needed > page->header.free_total) {
        /* Try compaction first */
        eb_page_compact(page);
        if (total_needed > page->header.free_total) {
            return EB_ERROR(EB_FULL, "Page is full");
        }
    }

    /* Check contiguous free space */
    uint16_t slots_end = page->header.slot_count * sizeof(eb_page_slot);
    uint16_t contiguous = page->header.free_end - slots_end;

    if (total_needed > contiguous) {
        eb_page_compact(page);
    }

    /* Allocate slot */
    uint16_t new_slot = page->header.slot_count;
    page->header.slot_count++;

    /* Allocate record space from end */
    page->header.free_end -= length;
    uint16_t record_offset = page->header.free_end;

    /* Set up slot */
    eb_page_slot *slot = eb_page_get_slot(page, new_slot);
    slot->offset = record_offset;
    slot->length = length;

    /* Copy record data */
    memcpy(page->data + record_offset, record, length);

    /* Update free space */
    page->header.free_start = page->header.slot_count * sizeof(eb_page_slot);
    page->header.free_total = page->header.free_end - page->header.free_start;

    if (slot_idx) {
        *slot_idx = new_slot;
    }

    page->header.flags |= EB_PAGE_FLAG_DIRTY;
    return EB_OK;
}

int eb_page_delete_record(eb_page *page, uint16_t slot_idx) {
    if (!page || slot_idx >= page->header.slot_count) {
        return EB_ERROR(EB_RANGE, "Invalid slot index");
    }

    eb_page_slot *slot = eb_page_get_slot(page, slot_idx);

    /* Mark slot as deleted (offset=0, length=0) */
    uint16_t freed = slot->length;
    slot->offset = 0;
    slot->length = 0;

    /* Update free space (actual space reclaimed on compaction) */
    page->header.free_total += freed;

    page->header.flags |= EB_PAGE_FLAG_DIRTY;
    return EB_OK;
}

int eb_page_update_record(eb_page *page, uint16_t slot_idx,
                          const void *record, uint16_t length) {
    if (!page || !record || slot_idx >= page->header.slot_count) {
        return EB_ERROR(EB_RANGE, "Invalid arguments");
    }

    eb_page_slot *slot = eb_page_get_slot(page, slot_idx);

    /* If new record fits in old space, update in place */
    if (length <= slot->length) {
        memcpy(page->data + slot->offset, record, length);
        if (length < slot->length) {
            page->header.free_total += slot->length - length;
            slot->length = length;
        }
        page->header.flags |= EB_PAGE_FLAG_DIRTY;
        return EB_OK;
    }

    /* Need more space - delete and reinsert */
    uint16_t old_length = slot->length;
    slot->offset = 0;
    slot->length = 0;
    page->header.free_total += old_length;

    /* Check if we have enough space */
    if (length > page->header.free_total) {
        return EB_ERROR(EB_FULL, "Record too large");
    }

    /* Compact and allocate new space */
    eb_page_compact(page);

    page->header.free_end -= length;
    slot->offset = page->header.free_end;
    slot->length = length;

    memcpy(page->data + slot->offset, record, length);

    page->header.free_total = page->header.free_end - page->header.free_start;
    page->header.flags |= EB_PAGE_FLAG_DIRTY;

    return EB_OK;
}

void eb_page_compact(eb_page *page) {
    if (!page || page->header.slot_count == 0) return;

    /* Allocate temp buffer for records */
    uint8_t temp[EB_PAGE_DATA_SIZE];
    uint16_t temp_offset = EB_PAGE_DATA_SIZE;

    /* Copy all valid records to temp buffer */
    for (uint16_t i = 0; i < page->header.slot_count; i++) {
        eb_page_slot *slot = eb_page_get_slot(page, i);
        if (slot->offset != 0 && slot->length != 0) {
            temp_offset -= slot->length;
            memcpy(temp + temp_offset, page->data + slot->offset, slot->length);
            slot->offset = temp_offset;
        }
    }

    /* Copy compacted records back */
    memcpy(page->data + temp_offset, temp + temp_offset,
           EB_PAGE_DATA_SIZE - temp_offset);

    page->header.free_end = temp_offset;
    page->header.free_start = page->header.slot_count * sizeof(eb_page_slot);
    page->header.free_total = page->header.free_end - page->header.free_start;
}

/* ============================================================================
 * Meta Page Implementation
 * ============================================================================ */

void eb_meta_page_init(eb_meta_page *meta) {
    memset(meta, 0, sizeof(eb_meta_page));

    meta->header.magic = EB_PAGE_MAGIC;
    meta->header.page_id = EB_PAGE_META_ID;
    meta->header.page_type = EB_PAGE_META;
    meta->header.version = 1;

    meta->db_version = 1;
    meta->page_size = EB_PAGE_SIZE;
    meta->creation_time = (uint64_t)time(NULL);

    meta->total_pages = 1;
    meta->free_page_count = 0;
    meta->free_list_head = EB_PAGE_INVALID;

    meta->catalog_root = EB_PAGE_INVALID;
    meta->data_root = EB_PAGE_INVALID;

    meta->checkpoint_lsn = EB_LSN_INVALID;
}

bool eb_meta_page_validate(const eb_meta_page *meta) {
    if (!meta) return false;
    if (meta->header.magic != EB_PAGE_MAGIC) return false;
    if (meta->header.page_type != EB_PAGE_META) return false;
    if (meta->header.page_id != EB_PAGE_META_ID) return false;
    if (meta->page_size != EB_PAGE_SIZE) return false;
    return true;
}

/* ============================================================================
 * Page File Implementation
 * ============================================================================ */

struct eb_page_file {
    int fd;
    char *path;
    eb_meta_page meta;
    bool meta_dirty;
};

eb_page_file *eb_page_file_open(const char *path, bool create) {
    if (!path) {
        EB_ERROR(EB_ERROR, "Invalid path");
        return NULL;
    }

    int flags = O_RDWR;
    if (create) {
        flags |= O_CREAT;
    }

    int fd = open(path, flags, 0644);
    if (fd < 0) {
        EB_ERROR(EB_CANTOPEN, "Cannot open file: %s", strerror(errno));
        return NULL;
    }

    eb_page_file *pf = eb_calloc(1, sizeof(eb_page_file));
    if (!pf) {
        close(fd);
        EB_ERROR_OOM();
        return NULL;
    }

    pf->fd = fd;
    pf->path = eb_strdup(path);

    /* Check file size */
    struct stat st;
    if (fstat(fd, &st) < 0) {
        eb_page_file_close(pf);
        EB_ERROR(EB_IOERR, "Cannot stat file: %s", strerror(errno));
        return NULL;
    }

    if (st.st_size == 0 && create) {
        /* Initialize new database */
        eb_meta_page_init(&pf->meta);
        eb_page_set_checksum((eb_page *)&pf->meta);

        if (pwrite(fd, &pf->meta, EB_PAGE_SIZE, 0) != EB_PAGE_SIZE) {
            eb_page_file_close(pf);
            EB_ERROR(EB_IOERR, "Cannot write meta page");
            return NULL;
        }
        fsync(fd);
    } else {
        /* Read existing meta page */
        if (pread(fd, &pf->meta, EB_PAGE_SIZE, 0) != EB_PAGE_SIZE) {
            eb_page_file_close(pf);
            EB_ERROR(EB_IOERR, "Cannot read meta page");
            return NULL;
        }

        if (!eb_meta_page_validate(&pf->meta)) {
            eb_page_file_close(pf);
            EB_ERROR(EB_CORRUPT, "Invalid meta page");
            return NULL;
        }

        if (!eb_page_verify_checksum((eb_page *)&pf->meta)) {
            eb_page_file_close(pf);
            EB_ERROR(EB_CORRUPT, "Meta page checksum mismatch");
            return NULL;
        }
    }

    return pf;
}

void eb_page_file_close(eb_page_file *pf) {
    if (!pf) return;

    /* Flush meta if dirty */
    if (pf->meta_dirty) {
        eb_page_set_checksum((eb_page *)&pf->meta);
        pwrite(pf->fd, &pf->meta, EB_PAGE_SIZE, 0);
        fsync(pf->fd);
    }

    if (pf->fd >= 0) {
        close(pf->fd);
    }
    eb_free(pf->path);
    eb_free(pf);
}

int eb_page_file_read(eb_page_file *pf, eb_page_id id, eb_page *page) {
    if (!pf || !page || id == EB_PAGE_INVALID) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    off_t offset = (off_t)id * EB_PAGE_SIZE;
    ssize_t n = pread(pf->fd, page, EB_PAGE_SIZE, offset);

    if (n != EB_PAGE_SIZE) {
        return EB_ERROR(EB_IOERR, "Read failed: %s",
                        n < 0 ? strerror(errno) : "short read");
    }

    if (page->header.magic != EB_PAGE_MAGIC) {
        return EB_ERROR(EB_CORRUPT, "Invalid page magic");
    }

    if (!eb_page_verify_checksum(page)) {
        return EB_ERROR(EB_CORRUPT, "Page checksum mismatch");
    }

    return EB_OK;
}

int eb_page_file_write(eb_page_file *pf, eb_page_id id, const eb_page *page) {
    if (!pf || !page || id == EB_PAGE_INVALID) {
        return EB_ERROR(EB_ERROR, "Invalid arguments");
    }

    /* Create mutable copy for checksum */
    eb_page temp = *page;
    eb_page_set_checksum(&temp);

    off_t offset = (off_t)id * EB_PAGE_SIZE;
    ssize_t n = pwrite(pf->fd, &temp, EB_PAGE_SIZE, offset);

    if (n != EB_PAGE_SIZE) {
        return EB_ERROR(EB_IOERR, "Write failed: %s",
                        n < 0 ? strerror(errno) : "short write");
    }

    return EB_OK;
}

int eb_page_file_sync(eb_page_file *pf) {
    if (!pf) return EB_ERROR(EB_ERROR, "Invalid file");

    if (pf->meta_dirty) {
        eb_page_set_checksum((eb_page *)&pf->meta);
        if (pwrite(pf->fd, &pf->meta, EB_PAGE_SIZE, 0) != EB_PAGE_SIZE) {
            return EB_ERROR(EB_IOERR, "Meta write failed");
        }
        pf->meta_dirty = false;
    }

    if (fsync(pf->fd) < 0) {
        return EB_ERROR(EB_IOERR, "fsync failed: %s", strerror(errno));
    }

    return EB_OK;
}

eb_page_id eb_page_file_alloc(eb_page_file *pf) {
    if (!pf) return EB_PAGE_INVALID;

    /* Check free list first */
    if (pf->meta.free_list_head != EB_PAGE_INVALID) {
        eb_page free_page;
        if (eb_page_file_read(pf, pf->meta.free_list_head, &free_page) == EB_OK) {
            eb_page_id id = pf->meta.free_list_head;
            pf->meta.free_list_head = free_page.header.next_page;
            pf->meta.free_page_count--;
            pf->meta_dirty = true;
            return id;
        }
    }

    /* Allocate new page at end */
    eb_page_id id = pf->meta.total_pages;
    pf->meta.total_pages++;
    pf->meta_dirty = true;

    /* Initialize and write empty page */
    eb_page new_page;
    eb_page_init(&new_page, id, EB_PAGE_FREE);
    eb_page_file_write(pf, id, &new_page);

    return id;
}

int eb_page_file_free(eb_page_file *pf, eb_page_id id) {
    if (!pf || id <= EB_PAGE_META_ID) {
        return EB_ERROR(EB_ERROR, "Invalid page id");
    }

    /* Read the page to update its next pointer */
    eb_page page;
    eb_page_init(&page, id, EB_PAGE_FREE);
    page.header.next_page = pf->meta.free_list_head;

    if (eb_page_file_write(pf, id, &page) != EB_OK) {
        return eb_error_code();
    }

    pf->meta.free_list_head = id;
    pf->meta.free_page_count++;
    pf->meta_dirty = true;

    return EB_OK;
}

uint32_t eb_page_file_page_count(eb_page_file *pf) {
    return pf ? pf->meta.total_pages : 0;
}

uint64_t eb_page_file_size(eb_page_file *pf) {
    if (!pf) return 0;
    return (uint64_t)pf->meta.total_pages * EB_PAGE_SIZE;
}
