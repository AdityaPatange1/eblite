/*
 * EBLite - Write-Ahead Log Implementation
 */

#include "wal.h"
#include "../core/memory.h"
#include "../core/error.h"
#include "../core/hash.h"
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdatomic.h>

/* WAL segment file format */
#define WAL_SEGMENT_MAGIC   0x57414C53  /* "WALS" */
#define WAL_SEGMENT_VERSION 1
#define WAL_SEGMENT_PREFIX  "wal_"
#define WAL_SEGMENT_SUFFIX  ".log"

/* Segment header */
typedef struct eb_wal_segment_header {
    uint32_t magic;
    uint32_t version;
    uint64_t segment_id;
    eb_lsn start_lsn;
    uint64_t created_time;
} eb_wal_segment_header;

/* WAL segment */
typedef struct eb_wal_segment {
    int fd;
    uint64_t segment_id;
    eb_lsn start_lsn;
    size_t size;
    size_t offset;
    char path[256];
} eb_wal_segment;

/* WAL manager */
struct eb_wal {
    char *wal_dir;
    eb_wal_config config;

    /* Segments */
    eb_wal_segment *current_segment;
    uint64_t next_segment_id;

    /* LSN tracking */
    atomic_uint_fast64_t current_lsn;
    atomic_uint_fast64_t flushed_lsn;
    eb_lsn checkpoint_lsn;

    /* Write buffer */
    uint8_t *buffer;
    size_t buffer_size;
    size_t buffer_used;

    /* Transaction LSN tracking */
    struct {
        uint32_t txn_id;
        eb_lsn last_lsn;
    } txn_lsns[1024];
    int txn_count;

    /* Statistics */
    atomic_uint_fast64_t bytes_written;
    atomic_uint_fast64_t records_written;
    atomic_uint_fast64_t flushes;
    atomic_uint_fast64_t syncs;

    /* Synchronization */
    pthread_mutex_t write_lock;
    pthread_mutex_t flush_lock;

    /* Group commit */
    pthread_cond_t flush_cond;
    pthread_t group_commit_thread;
    bool group_commit_running;
};

/* WAL record (for reading) */
struct eb_wal_record {
    eb_wal_header header;
    uint8_t data[];
};

/* WAL iterator */
struct eb_wal_iterator {
    eb_wal *wal;
    eb_lsn current_lsn;
    eb_wal_segment *segment;
    size_t segment_offset;
    eb_wal_record *current_record;
    size_t record_capacity;
};

/* ============================================================================
 * Internal Helpers
 * ============================================================================ */

static void segment_path(const char *dir, uint64_t seg_id, char *path, size_t len) {
    snprintf(path, len, "%s/%s%08llu%s", dir, WAL_SEGMENT_PREFIX,
             (unsigned long long)seg_id, WAL_SEGMENT_SUFFIX);
}

static eb_wal_segment *segment_create(const char *dir, uint64_t seg_id,
                                       eb_lsn start_lsn, size_t max_size) {
    eb_wal_segment *seg = eb_calloc(1, sizeof(eb_wal_segment));
    if (!seg) return NULL;

    seg->segment_id = seg_id;
    seg->start_lsn = start_lsn;
    segment_path(dir, seg_id, seg->path, sizeof(seg->path));

    seg->fd = open(seg->path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (seg->fd < 0) {
        eb_free(seg);
        return NULL;
    }

    /* Write segment header */
    eb_wal_segment_header header = {
        .magic = WAL_SEGMENT_MAGIC,
        .version = WAL_SEGMENT_VERSION,
        .segment_id = seg_id,
        .start_lsn = start_lsn,
        .created_time = (uint64_t)time(NULL)
    };

    if (write(seg->fd, &header, sizeof(header)) != sizeof(header)) {
        close(seg->fd);
        unlink(seg->path);
        eb_free(seg);
        return NULL;
    }

    seg->offset = sizeof(header);
    seg->size = max_size;

    return seg;
}

static eb_wal_segment *segment_open(const char *path) {
    eb_wal_segment *seg = eb_calloc(1, sizeof(eb_wal_segment));
    if (!seg) return NULL;

    strncpy(seg->path, path, sizeof(seg->path) - 1);

    seg->fd = open(path, O_RDWR);
    if (seg->fd < 0) {
        eb_free(seg);
        return NULL;
    }

    /* Read header */
    eb_wal_segment_header header;
    if (read(seg->fd, &header, sizeof(header)) != sizeof(header)) {
        close(seg->fd);
        eb_free(seg);
        return NULL;
    }

    if (header.magic != WAL_SEGMENT_MAGIC) {
        close(seg->fd);
        eb_free(seg);
        return NULL;
    }

    seg->segment_id = header.segment_id;
    seg->start_lsn = header.start_lsn;

    /* Get file size */
    struct stat st;
    fstat(seg->fd, &st);
    seg->size = st.st_size;
    seg->offset = seg->size;

    return seg;
}

static void segment_close(eb_wal_segment *seg) {
    if (!seg) return;
    if (seg->fd >= 0) {
        close(seg->fd);
    }
    eb_free(seg);
}

static eb_lsn get_txn_prev_lsn(eb_wal *wal, uint32_t txn_id) {
    for (int i = 0; i < wal->txn_count; i++) {
        if (wal->txn_lsns[i].txn_id == txn_id) {
            return wal->txn_lsns[i].last_lsn;
        }
    }
    return EB_LSN_INVALID;
}

static void set_txn_last_lsn(eb_wal *wal, uint32_t txn_id, eb_lsn lsn) {
    for (int i = 0; i < wal->txn_count; i++) {
        if (wal->txn_lsns[i].txn_id == txn_id) {
            wal->txn_lsns[i].last_lsn = lsn;
            return;
        }
    }
    /* New transaction */
    if (wal->txn_count < 1024) {
        wal->txn_lsns[wal->txn_count].txn_id = txn_id;
        wal->txn_lsns[wal->txn_count].last_lsn = lsn;
        wal->txn_count++;
    }
}

static void remove_txn(eb_wal *wal, uint32_t txn_id) {
    for (int i = 0; i < wal->txn_count; i++) {
        if (wal->txn_lsns[i].txn_id == txn_id) {
            wal->txn_lsns[i] = wal->txn_lsns[wal->txn_count - 1];
            wal->txn_count--;
            return;
        }
    }
}

static int ensure_segment_space(eb_wal *wal, size_t needed) {
    if (!wal->current_segment) {
        wal->current_segment = segment_create(wal->wal_dir, wal->next_segment_id++,
                                               atomic_load(&wal->current_lsn),
                                               wal->config.segment_size);
        if (!wal->current_segment) {
            return EB_ERROR(EB_IOERR, "Cannot create WAL segment");
        }
    }

    if (wal->current_segment->offset + needed > wal->config.segment_size) {
        /* Rotate to new segment */
        eb_wal_sync(wal);
        segment_close(wal->current_segment);

        wal->current_segment = segment_create(wal->wal_dir, wal->next_segment_id++,
                                               atomic_load(&wal->current_lsn),
                                               wal->config.segment_size);
        if (!wal->current_segment) {
            return EB_ERROR(EB_IOERR, "Cannot create WAL segment");
        }
    }

    return EB_OK;
}

static eb_lsn write_record(eb_wal *wal, eb_wal_header *header,
                            const void *data, size_t data_len) {
    size_t total_len = sizeof(eb_wal_header) + data_len;
    header->length = total_len;

    /* Allocate LSN */
    eb_lsn lsn = atomic_fetch_add(&wal->current_lsn, total_len);
    header->lsn = lsn;

    /* Calculate checksum */
    header->checksum = 0;
    uint32_t crc = eb_crc32c(header, sizeof(eb_wal_header));
    if (data && data_len > 0) {
        crc = eb_crc32c_update(crc, data, data_len);
    }
    header->checksum = crc ^ 0xFFFFFFFF;

    /* Ensure segment has space */
    if (ensure_segment_space(wal, total_len) != EB_OK) {
        return EB_LSN_INVALID;
    }

    /* Write to buffer */
    if (wal->buffer_used + total_len > wal->buffer_size) {
        /* Flush buffer first */
        eb_wal_flush(wal);
    }

    memcpy(wal->buffer + wal->buffer_used, header, sizeof(eb_wal_header));
    wal->buffer_used += sizeof(eb_wal_header);

    if (data && data_len > 0) {
        memcpy(wal->buffer + wal->buffer_used, data, data_len);
        wal->buffer_used += data_len;
    }

    atomic_fetch_add(&wal->bytes_written, total_len);
    atomic_fetch_add(&wal->records_written, 1);

    return lsn;
}

static void *group_commit_thread(void *arg) {
    eb_wal *wal = arg;

    while (wal->group_commit_running) {
        pthread_mutex_lock(&wal->flush_lock);

        /* Wait for timeout or buffer threshold */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += wal->config.group_commit_ms * 1000000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000;
        }

        pthread_cond_timedwait(&wal->flush_cond, &wal->flush_lock, &ts);

        if (wal->buffer_used > 0) {
            eb_wal_sync(wal);
        }

        pthread_mutex_unlock(&wal->flush_lock);
    }

    return NULL;
}

/* ============================================================================
 * WAL API Implementation
 * ============================================================================ */

eb_wal *eb_wal_create(const eb_wal_config *config) {
    if (!config || !config->wal_dir) {
        EB_ERROR(EB_ERROR, "Invalid WAL configuration");
        return NULL;
    }

    /* Create WAL directory if needed */
    mkdir(config->wal_dir, 0755);

    eb_wal *wal = eb_calloc(1, sizeof(eb_wal));
    if (!wal) {
        EB_ERROR_OOM();
        return NULL;
    }

    wal->wal_dir = eb_strdup(config->wal_dir);
    wal->config = *config;

    /* Set defaults */
    if (wal->config.segment_size == 0) {
        wal->config.segment_size = EB_WAL_DEFAULT_SEGMENT_SIZE;
    }
    if (wal->config.buffer_size == 0) {
        wal->config.buffer_size = EB_WAL_DEFAULT_BUFFER_SIZE;
    }
    if (wal->config.max_segments == 0) {
        wal->config.max_segments = EB_WAL_DEFAULT_MAX_SEGMENTS;
    }

    /* Allocate buffer */
    wal->buffer = eb_malloc(wal->config.buffer_size);
    if (!wal->buffer) {
        eb_free(wal->wal_dir);
        eb_free(wal);
        EB_ERROR_OOM();
        return NULL;
    }

    wal->buffer_size = wal->config.buffer_size;
    atomic_store(&wal->current_lsn, 1);  /* Start at LSN 1 */
    atomic_store(&wal->flushed_lsn, 0);

    pthread_mutex_init(&wal->write_lock, NULL);
    pthread_mutex_init(&wal->flush_lock, NULL);
    pthread_cond_init(&wal->flush_cond, NULL);

    /* Start group commit thread if enabled */
    if (wal->config.group_commit_ms > 0) {
        wal->group_commit_running = true;
        pthread_create(&wal->group_commit_thread, NULL, group_commit_thread, wal);
    }

    return wal;
}

eb_wal *eb_wal_create_default(const char *wal_dir) {
    eb_wal_config config = {
        .wal_dir = wal_dir,
        .segment_size = EB_WAL_DEFAULT_SEGMENT_SIZE,
        .buffer_size = EB_WAL_DEFAULT_BUFFER_SIZE,
        .sync_on_commit = true,
        .group_commit_ms = 0,
        .max_segments = EB_WAL_DEFAULT_MAX_SEGMENTS
    };
    return eb_wal_create(&config);
}

eb_wal *eb_wal_open(const char *wal_dir) {
    eb_wal_config config = {
        .wal_dir = wal_dir,
        .segment_size = EB_WAL_DEFAULT_SEGMENT_SIZE,
        .buffer_size = EB_WAL_DEFAULT_BUFFER_SIZE,
        .sync_on_commit = true,
        .group_commit_ms = 0,
        .max_segments = EB_WAL_DEFAULT_MAX_SEGMENTS
    };

    eb_wal *wal = eb_wal_create(&config);
    if (!wal) return NULL;

    /* Find existing segments */
    DIR *dir = opendir(wal_dir);
    if (dir) {
        struct dirent *ent;
        eb_lsn max_lsn = 0;
        uint64_t max_seg_id = 0;

        while ((ent = readdir(dir)) != NULL) {
            if (strncmp(ent->d_name, WAL_SEGMENT_PREFIX, strlen(WAL_SEGMENT_PREFIX)) == 0) {
                char path[512];
                snprintf(path, sizeof(path), "%s/%s", wal_dir, ent->d_name);

                eb_wal_segment *seg = segment_open(path);
                if (seg) {
                    if (seg->segment_id > max_seg_id) {
                        max_seg_id = seg->segment_id;
                        if (wal->current_segment) {
                            segment_close(wal->current_segment);
                        }
                        wal->current_segment = seg;
                    } else {
                        segment_close(seg);
                    }

                    /* Scan for max LSN */
                    /* TODO: Full segment scan for recovery */
                }
            }
        }
        closedir(dir);

        wal->next_segment_id = max_seg_id + 1;
        if (wal->current_segment) {
            atomic_store(&wal->current_lsn, wal->current_segment->start_lsn +
                         wal->current_segment->offset);
        }
    }

    return wal;
}

void eb_wal_close(eb_wal *wal) {
    if (!wal) return;

    /* Stop group commit thread */
    if (wal->group_commit_running) {
        wal->group_commit_running = false;
        pthread_cond_signal(&wal->flush_cond);
        pthread_join(wal->group_commit_thread, NULL);
    }

    /* Final flush */
    eb_wal_sync(wal);

    if (wal->current_segment) {
        segment_close(wal->current_segment);
    }

    pthread_mutex_destroy(&wal->write_lock);
    pthread_mutex_destroy(&wal->flush_lock);
    pthread_cond_destroy(&wal->flush_cond);

    eb_free(wal->buffer);
    eb_free(wal->wal_dir);
    eb_free(wal);
}

eb_lsn eb_wal_log_begin(eb_wal *wal, uint32_t txn_id) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_BEGIN,
        .txn_id = txn_id,
        .prev_lsn = EB_LSN_INVALID
    };

    eb_lsn lsn = write_record(wal, &header, NULL, 0);
    set_txn_last_lsn(wal, txn_id, lsn);

    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_commit(eb_wal *wal, uint32_t txn_id) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_COMMIT,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, NULL, 0);
    remove_txn(wal, txn_id);

    pthread_mutex_unlock(&wal->write_lock);

    if (wal->config.sync_on_commit) {
        eb_wal_sync(wal);
    }

    return lsn;
}

eb_lsn eb_wal_log_abort(eb_wal *wal, uint32_t txn_id) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_ABORT,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, NULL, 0);
    remove_txn(wal, txn_id);

    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_update(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t offset,
                          const void *old_data, uint16_t old_len,
                          const void *new_data, uint16_t new_len) {
    pthread_mutex_lock(&wal->write_lock);

    /* Build record data */
    size_t data_len = sizeof(eb_page_id) + 4 * sizeof(uint16_t) + old_len + new_len;
    uint8_t *data = eb_malloc(data_len);
    if (!data) {
        pthread_mutex_unlock(&wal->write_lock);
        return EB_LSN_INVALID;
    }

    uint8_t *p = data;
    memcpy(p, &page_id, sizeof(page_id)); p += sizeof(page_id);
    memcpy(p, &offset, sizeof(offset)); p += sizeof(offset);
    memcpy(p, &old_len, sizeof(old_len)); p += sizeof(old_len);
    memcpy(p, &new_len, sizeof(new_len)); p += sizeof(new_len);
    uint16_t zero = 0;
    memcpy(p, &zero, sizeof(zero)); p += sizeof(zero);
    if (old_len > 0) {
        memcpy(p, old_data, old_len); p += old_len;
    }
    if (new_len > 0) {
        memcpy(p, new_data, new_len);
    }

    eb_wal_header header = {
        .type = EB_WAL_UPDATE,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, data, data_len);
    set_txn_last_lsn(wal, txn_id, lsn);

    eb_free(data);
    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_insert(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t slot_idx, const void *data, uint16_t len) {
    pthread_mutex_lock(&wal->write_lock);

    size_t data_len = sizeof(page_id) + sizeof(slot_idx) + sizeof(len) + len;
    uint8_t *buf = eb_malloc(data_len);
    if (!buf) {
        pthread_mutex_unlock(&wal->write_lock);
        return EB_LSN_INVALID;
    }

    uint8_t *p = buf;
    memcpy(p, &page_id, sizeof(page_id)); p += sizeof(page_id);
    memcpy(p, &slot_idx, sizeof(slot_idx)); p += sizeof(slot_idx);
    memcpy(p, &len, sizeof(len)); p += sizeof(len);
    memcpy(p, data, len);

    eb_wal_header header = {
        .type = EB_WAL_INSERT,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, buf, data_len);
    set_txn_last_lsn(wal, txn_id, lsn);

    eb_free(buf);
    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_delete(eb_wal *wal, uint32_t txn_id, eb_page_id page_id,
                          uint16_t slot_idx, const void *data, uint16_t len) {
    pthread_mutex_lock(&wal->write_lock);

    size_t data_len = sizeof(page_id) + sizeof(slot_idx) + sizeof(len) + len;
    uint8_t *buf = eb_malloc(data_len);
    if (!buf) {
        pthread_mutex_unlock(&wal->write_lock);
        return EB_LSN_INVALID;
    }

    uint8_t *p = buf;
    memcpy(p, &page_id, sizeof(page_id)); p += sizeof(page_id);
    memcpy(p, &slot_idx, sizeof(slot_idx)); p += sizeof(slot_idx);
    memcpy(p, &len, sizeof(len)); p += sizeof(len);
    memcpy(p, data, len);

    eb_wal_header header = {
        .type = EB_WAL_DELETE,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, buf, data_len);
    set_txn_last_lsn(wal, txn_id, lsn);

    eb_free(buf);
    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_clr(eb_wal *wal, uint32_t txn_id, eb_lsn undo_next_lsn,
                       eb_page_id page_id, uint16_t offset,
                       const void *data, uint16_t len) {
    pthread_mutex_lock(&wal->write_lock);

    size_t data_len = sizeof(undo_next_lsn) + sizeof(page_id) +
                      sizeof(offset) + sizeof(len) + len;
    uint8_t *buf = eb_malloc(data_len);
    if (!buf) {
        pthread_mutex_unlock(&wal->write_lock);
        return EB_LSN_INVALID;
    }

    uint8_t *p = buf;
    memcpy(p, &undo_next_lsn, sizeof(undo_next_lsn)); p += sizeof(undo_next_lsn);
    memcpy(p, &page_id, sizeof(page_id)); p += sizeof(page_id);
    memcpy(p, &offset, sizeof(offset)); p += sizeof(offset);
    memcpy(p, &len, sizeof(len)); p += sizeof(len);
    memcpy(p, data, len);

    eb_wal_header header = {
        .type = EB_WAL_CLR,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, buf, data_len);
    set_txn_last_lsn(wal, txn_id, lsn);

    eb_free(buf);
    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_page_alloc(eb_wal *wal, uint32_t txn_id, eb_page_id page_id) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_PAGE_ALLOC,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, &page_id, sizeof(page_id));
    set_txn_last_lsn(wal, txn_id, lsn);

    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_log_page_free(eb_wal *wal, uint32_t txn_id, eb_page_id page_id) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_PAGE_FREE,
        .txn_id = txn_id,
        .prev_lsn = get_txn_prev_lsn(wal, txn_id)
    };

    eb_lsn lsn = write_record(wal, &header, &page_id, sizeof(page_id));
    set_txn_last_lsn(wal, txn_id, lsn);

    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_checkpoint_begin(eb_wal *wal) {
    pthread_mutex_lock(&wal->write_lock);

    eb_wal_header header = {
        .type = EB_WAL_CHECKPOINT_BEGIN,
        .txn_id = 0,
        .prev_lsn = EB_LSN_INVALID
    };

    eb_lsn lsn = write_record(wal, &header, NULL, 0);

    pthread_mutex_unlock(&wal->write_lock);
    return lsn;
}

eb_lsn eb_wal_checkpoint_end(eb_wal *wal,
                              const eb_wal_txn_entry *txns, uint32_t txn_count,
                              const eb_wal_dirty_entry *dirty, uint32_t dirty_count) {
    pthread_mutex_lock(&wal->write_lock);

    size_t data_len = 2 * sizeof(uint32_t) + sizeof(eb_lsn) +
                      txn_count * sizeof(eb_wal_txn_entry) +
                      dirty_count * sizeof(eb_wal_dirty_entry);

    uint8_t *buf = eb_malloc(data_len);
    if (!buf) {
        pthread_mutex_unlock(&wal->write_lock);
        return EB_LSN_INVALID;
    }

    uint8_t *p = buf;
    memcpy(p, &txn_count, sizeof(txn_count)); p += sizeof(txn_count);
    memcpy(p, &dirty_count, sizeof(dirty_count)); p += sizeof(dirty_count);

    eb_lsn min_lsn = EB_LSN_INVALID;
    for (uint32_t i = 0; i < txn_count; i++) {
        if (min_lsn == EB_LSN_INVALID || txns[i].last_lsn < min_lsn) {
            min_lsn = txns[i].last_lsn;
        }
    }
    memcpy(p, &min_lsn, sizeof(min_lsn)); p += sizeof(min_lsn);

    if (txn_count > 0) {
        memcpy(p, txns, txn_count * sizeof(eb_wal_txn_entry));
        p += txn_count * sizeof(eb_wal_txn_entry);
    }
    if (dirty_count > 0) {
        memcpy(p, dirty, dirty_count * sizeof(eb_wal_dirty_entry));
    }

    eb_wal_header header = {
        .type = EB_WAL_CHECKPOINT_END,
        .txn_id = 0,
        .prev_lsn = EB_LSN_INVALID
    };

    eb_lsn lsn = write_record(wal, &header, buf, data_len);
    wal->checkpoint_lsn = lsn;

    eb_free(buf);
    pthread_mutex_unlock(&wal->write_lock);

    eb_wal_sync(wal);
    return lsn;
}

eb_lsn eb_wal_last_checkpoint(eb_wal *wal) {
    return wal ? wal->checkpoint_lsn : EB_LSN_INVALID;
}

int eb_wal_flush(eb_wal *wal) {
    if (!wal || wal->buffer_used == 0) return EB_OK;

    pthread_mutex_lock(&wal->flush_lock);

    if (wal->current_segment && wal->buffer_used > 0) {
        ssize_t written = write(wal->current_segment->fd, wal->buffer, wal->buffer_used);
        if (written != (ssize_t)wal->buffer_used) {
            pthread_mutex_unlock(&wal->flush_lock);
            return EB_ERROR(EB_IOERR, "WAL write failed");
        }

        wal->current_segment->offset += wal->buffer_used;
        wal->buffer_used = 0;
        atomic_fetch_add(&wal->flushes, 1);
    }

    pthread_mutex_unlock(&wal->flush_lock);
    return EB_OK;
}

int eb_wal_sync(eb_wal *wal) {
    int err = eb_wal_flush(wal);
    if (err != EB_OK) return err;

    pthread_mutex_lock(&wal->flush_lock);

    if (wal->current_segment) {
        if (fsync(wal->current_segment->fd) < 0) {
            pthread_mutex_unlock(&wal->flush_lock);
            return EB_ERROR(EB_IOERR, "fsync failed");
        }

        atomic_store(&wal->flushed_lsn, atomic_load(&wal->current_lsn));
        atomic_fetch_add(&wal->syncs, 1);
    }

    pthread_mutex_unlock(&wal->flush_lock);
    return EB_OK;
}

int eb_wal_flush_to_lsn(eb_wal *wal, eb_lsn lsn) {
    if (atomic_load(&wal->flushed_lsn) >= lsn) {
        return EB_OK;
    }
    return eb_wal_sync(wal);
}

eb_lsn eb_wal_flushed_lsn(eb_wal *wal) {
    return wal ? atomic_load(&wal->flushed_lsn) : EB_LSN_INVALID;
}

uint64_t eb_wal_size(eb_wal *wal) {
    if (!wal) return 0;
    return atomic_load(&wal->bytes_written);
}

int eb_wal_segment_count(eb_wal *wal) {
    if (!wal) return 0;
    return (int)wal->next_segment_id;
}

void eb_wal_get_stats(eb_wal *wal, eb_wal_stats *stats) {
    if (!wal || !stats) return;

    stats->current_lsn = atomic_load(&wal->current_lsn);
    stats->flushed_lsn = atomic_load(&wal->flushed_lsn);
    stats->checkpoint_lsn = wal->checkpoint_lsn;
    stats->bytes_written = atomic_load(&wal->bytes_written);
    stats->records_written = atomic_load(&wal->records_written);
    stats->flushes = atomic_load(&wal->flushes);
    stats->syncs = atomic_load(&wal->syncs);
    stats->segment_count = (int)wal->next_segment_id;
}

/* Iterator implementation */
eb_wal_iterator *eb_wal_iterator_create(eb_wal *wal, eb_lsn start_lsn) {
    eb_wal_iterator *iter = eb_calloc(1, sizeof(eb_wal_iterator));
    if (!iter) return NULL;

    iter->wal = wal;
    iter->current_lsn = start_lsn;
    iter->record_capacity = 4096;
    iter->current_record = eb_malloc(iter->record_capacity);

    return iter;
}

eb_wal_iterator *eb_wal_iterator_create_all(eb_wal *wal) {
    return eb_wal_iterator_create(wal, 1);
}

eb_wal_record *eb_wal_iterator_next(eb_wal_iterator *iter) {
    /* TODO: Implement full WAL scanning */
    return NULL;
}

void eb_wal_iterator_destroy(eb_wal_iterator *iter) {
    if (iter) {
        eb_free(iter->current_record);
        eb_free(iter);
    }
}

eb_wal_header *eb_wal_record_header(eb_wal_record *rec) {
    return rec ? &rec->header : NULL;
}

const void *eb_wal_record_data(eb_wal_record *rec) {
    return rec ? rec->data : NULL;
}

size_t eb_wal_record_data_len(eb_wal_record *rec) {
    return rec ? rec->header.length - sizeof(eb_wal_header) : 0;
}
