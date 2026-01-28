/*
 * EBLite - Hash Functions Implementation
 */

#include "hash.h"
#include "memory.h"
#include <string.h>
#include <math.h>
#include <stdbool.h>

/* ============================================================================
 * FNV-1a Implementation
 * ============================================================================ */

#define FNV1A_32_INIT  0x811c9dc5U
#define FNV1A_32_PRIME 0x01000193U
#define FNV1A_64_INIT  0xcbf29ce484222325ULL
#define FNV1A_64_PRIME 0x100000001b3ULL

uint32_t eb_fnv1a_32(const void *data, size_t len) {
    const uint8_t *bytes = data;
    uint32_t hash = FNV1A_32_INIT;

    for (size_t i = 0; i < len; i++) {
        hash ^= bytes[i];
        hash *= FNV1A_32_PRIME;
    }

    return hash;
}

uint64_t eb_fnv1a_64(const void *data, size_t len) {
    const uint8_t *bytes = data;
    uint64_t hash = FNV1A_64_INIT;

    for (size_t i = 0; i < len; i++) {
        hash ^= bytes[i];
        hash *= FNV1A_64_PRIME;
    }

    return hash;
}

uint64_t eb_hash_string(const char *str) {
    if (!str) return 0;
    return eb_fnv1a_64(str, strlen(str));
}

uint64_t eb_hash_int(int64_t value) {
    /* Mix bits for better distribution */
    uint64_t x = (uint64_t)value;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x = x ^ (x >> 31);
    return x;
}

uint64_t eb_hash_ptr(const void *ptr) {
    return eb_hash_int((int64_t)(uintptr_t)ptr);
}

/* ============================================================================
 * xxHash64 Implementation
 * ============================================================================ */

#define XXH64_PRIME1 0x9E3779B185EBCA87ULL
#define XXH64_PRIME2 0xC2B2AE3D27D4EB4FULL
#define XXH64_PRIME3 0x165667B19E3779F9ULL
#define XXH64_PRIME4 0x85EBCA77C2B2AE63ULL
#define XXH64_PRIME5 0x27D4EB2F165667C5ULL

static inline uint64_t xxh64_rotl(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t xxh64_round(uint64_t acc, uint64_t input) {
    acc += input * XXH64_PRIME2;
    acc = xxh64_rotl(acc, 31);
    acc *= XXH64_PRIME1;
    return acc;
}

static inline uint64_t xxh64_merge_round(uint64_t acc, uint64_t val) {
    val = xxh64_round(0, val);
    acc ^= val;
    acc = acc * XXH64_PRIME1 + XXH64_PRIME4;
    return acc;
}

static inline uint64_t xxh64_avalanche(uint64_t hash) {
    hash ^= hash >> 33;
    hash *= XXH64_PRIME2;
    hash ^= hash >> 29;
    hash *= XXH64_PRIME3;
    hash ^= hash >> 32;
    return hash;
}

static inline uint64_t read64le(const uint8_t *p) {
    return (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

static inline uint32_t read32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint64_t eb_xxhash64(const void *data, size_t len, uint64_t seed) {
    const uint8_t *p = data;
    const uint8_t *end = p + len;
    uint64_t hash;

    if (len >= 32) {
        const uint8_t *limit = end - 32;
        uint64_t v1 = seed + XXH64_PRIME1 + XXH64_PRIME2;
        uint64_t v2 = seed + XXH64_PRIME2;
        uint64_t v3 = seed + 0;
        uint64_t v4 = seed - XXH64_PRIME1;

        do {
            v1 = xxh64_round(v1, read64le(p)); p += 8;
            v2 = xxh64_round(v2, read64le(p)); p += 8;
            v3 = xxh64_round(v3, read64le(p)); p += 8;
            v4 = xxh64_round(v4, read64le(p)); p += 8;
        } while (p <= limit);

        hash = xxh64_rotl(v1, 1) + xxh64_rotl(v2, 7) +
               xxh64_rotl(v3, 12) + xxh64_rotl(v4, 18);
        hash = xxh64_merge_round(hash, v1);
        hash = xxh64_merge_round(hash, v2);
        hash = xxh64_merge_round(hash, v3);
        hash = xxh64_merge_round(hash, v4);
    } else {
        hash = seed + XXH64_PRIME5;
    }

    hash += (uint64_t)len;

    /* Process remaining 8-byte chunks */
    while (p + 8 <= end) {
        uint64_t k1 = xxh64_round(0, read64le(p));
        hash ^= k1;
        hash = xxh64_rotl(hash, 27) * XXH64_PRIME1 + XXH64_PRIME4;
        p += 8;
    }

    /* Process remaining 4-byte chunk */
    if (p + 4 <= end) {
        hash ^= (uint64_t)read32le(p) * XXH64_PRIME1;
        hash = xxh64_rotl(hash, 23) * XXH64_PRIME2 + XXH64_PRIME3;
        p += 4;
    }

    /* Process remaining bytes */
    while (p < end) {
        hash ^= (*p) * XXH64_PRIME5;
        hash = xxh64_rotl(hash, 11) * XXH64_PRIME1;
        p++;
    }

    return xxh64_avalanche(hash);
}

uint32_t eb_xxhash32(const void *data, size_t len, uint32_t seed) {
    /* Simplified 32-bit version */
    return (uint32_t)(eb_xxhash64(data, len, seed) & 0xFFFFFFFF);
}

/* Streaming xxHash64 state */
struct eb_xxhash64_state {
    uint64_t total_len;
    uint64_t v1, v2, v3, v4;
    uint64_t mem64[4];
    uint32_t memsize;
    uint64_t seed;
};

eb_xxhash64_state *eb_xxhash64_create(uint64_t seed) {
    eb_xxhash64_state *state = eb_calloc(1, sizeof(eb_xxhash64_state));
    if (state) {
        eb_xxhash64_reset(state, seed);
    }
    return state;
}

void eb_xxhash64_reset(eb_xxhash64_state *state, uint64_t seed) {
    state->seed = seed;
    state->v1 = seed + XXH64_PRIME1 + XXH64_PRIME2;
    state->v2 = seed + XXH64_PRIME2;
    state->v3 = seed + 0;
    state->v4 = seed - XXH64_PRIME1;
    state->total_len = 0;
    state->memsize = 0;
}

void eb_xxhash64_update(eb_xxhash64_state *state, const void *data, size_t len) {
    const uint8_t *p = data;
    const uint8_t *end = p + len;

    state->total_len += len;

    /* Fill buffer */
    if (state->memsize + len < 32) {
        memcpy((uint8_t *)state->mem64 + state->memsize, p, len);
        state->memsize += len;
        return;
    }

    /* Process buffer */
    if (state->memsize) {
        size_t fill = 32 - state->memsize;
        memcpy((uint8_t *)state->mem64 + state->memsize, p, fill);
        p += fill;

        state->v1 = xxh64_round(state->v1, state->mem64[0]);
        state->v2 = xxh64_round(state->v2, state->mem64[1]);
        state->v3 = xxh64_round(state->v3, state->mem64[2]);
        state->v4 = xxh64_round(state->v4, state->mem64[3]);
        state->memsize = 0;
    }

    /* Process blocks */
    if (p + 32 <= end) {
        const uint8_t *limit = end - 32;
        do {
            state->v1 = xxh64_round(state->v1, read64le(p)); p += 8;
            state->v2 = xxh64_round(state->v2, read64le(p)); p += 8;
            state->v3 = xxh64_round(state->v3, read64le(p)); p += 8;
            state->v4 = xxh64_round(state->v4, read64le(p)); p += 8;
        } while (p <= limit);
    }

    /* Save remaining */
    if (p < end) {
        memcpy(state->mem64, p, end - p);
        state->memsize = end - p;
    }
}

uint64_t eb_xxhash64_digest(eb_xxhash64_state *state) {
    uint64_t hash;
    const uint8_t *p = (const uint8_t *)state->mem64;
    const uint8_t *end = p + state->memsize;

    if (state->total_len >= 32) {
        hash = xxh64_rotl(state->v1, 1) + xxh64_rotl(state->v2, 7) +
               xxh64_rotl(state->v3, 12) + xxh64_rotl(state->v4, 18);
        hash = xxh64_merge_round(hash, state->v1);
        hash = xxh64_merge_round(hash, state->v2);
        hash = xxh64_merge_round(hash, state->v3);
        hash = xxh64_merge_round(hash, state->v4);
    } else {
        hash = state->seed + XXH64_PRIME5;
    }

    hash += state->total_len;

    while (p + 8 <= end) {
        uint64_t k1 = xxh64_round(0, read64le(p));
        hash ^= k1;
        hash = xxh64_rotl(hash, 27) * XXH64_PRIME1 + XXH64_PRIME4;
        p += 8;
    }

    if (p + 4 <= end) {
        hash ^= (uint64_t)read32le(p) * XXH64_PRIME1;
        hash = xxh64_rotl(hash, 23) * XXH64_PRIME2 + XXH64_PRIME3;
        p += 4;
    }

    while (p < end) {
        hash ^= (*p) * XXH64_PRIME5;
        hash = xxh64_rotl(hash, 11) * XXH64_PRIME1;
        p++;
    }

    return xxh64_avalanche(hash);
}

void eb_xxhash64_destroy(eb_xxhash64_state *state) {
    eb_free(state);
}

/* ============================================================================
 * MurmurHash3 Implementation
 * ============================================================================ */

static inline uint32_t rotl32(uint32_t x, int8_t r) {
    return (x << r) | (x >> (32 - r));
}

static inline uint64_t rotl64(uint64_t x, int8_t r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint32_t fmix32(uint32_t h) {
    h ^= h >> 16;
    h *= 0x85ebca6b;
    h ^= h >> 13;
    h *= 0xc2b2ae35;
    h ^= h >> 16;
    return h;
}

static inline uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

uint32_t eb_murmur3_32(const void *data, size_t len, uint32_t seed) {
    const uint8_t *bytes = data;
    const int nblocks = len / 4;

    uint32_t h1 = seed;
    const uint32_t c1 = 0xcc9e2d51;
    const uint32_t c2 = 0x1b873593;

    /* Body */
    const uint32_t *blocks = (const uint32_t *)(bytes + nblocks * 4);
    for (int i = -nblocks; i; i++) {
        uint32_t k1;
        memcpy(&k1, blocks + i, sizeof(k1));

        k1 *= c1;
        k1 = rotl32(k1, 15);
        k1 *= c2;

        h1 ^= k1;
        h1 = rotl32(h1, 13);
        h1 = h1 * 5 + 0xe6546b64;
    }

    /* Tail */
    const uint8_t *tail = bytes + nblocks * 4;
    uint32_t k1 = 0;

    switch (len & 3) {
    case 3: k1 ^= tail[2] << 16; /* fallthrough */
    case 2: k1 ^= tail[1] << 8;  /* fallthrough */
    case 1: k1 ^= tail[0];
            k1 *= c1;
            k1 = rotl32(k1, 15);
            k1 *= c2;
            h1 ^= k1;
    }

    /* Finalization */
    h1 ^= len;
    h1 = fmix32(h1);

    return h1;
}

void eb_murmur3_128(const void *data, size_t len, uint32_t seed, void *out) {
    const uint8_t *bytes = data;
    const int nblocks = len / 16;

    uint64_t h1 = seed;
    uint64_t h2 = seed;

    const uint64_t c1 = 0x87c37b91114253d5ULL;
    const uint64_t c2 = 0x4cf5ad432745937fULL;

    /* Body */
    const uint64_t *blocks = (const uint64_t *)bytes;
    for (int i = 0; i < nblocks; i++) {
        uint64_t k1, k2;
        memcpy(&k1, blocks + i * 2, sizeof(k1));
        memcpy(&k2, blocks + i * 2 + 1, sizeof(k2));

        k1 *= c1;
        k1 = rotl64(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        h1 = rotl64(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52dce729;

        k2 *= c2;
        k2 = rotl64(k2, 33);
        k2 *= c1;
        h2 ^= k2;
        h2 = rotl64(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495ab5;
    }

    /* Tail */
    const uint8_t *tail = bytes + nblocks * 16;
    uint64_t k1 = 0;
    uint64_t k2 = 0;

    switch (len & 15) {
    case 15: k2 ^= (uint64_t)tail[14] << 48; /* fallthrough */
    case 14: k2 ^= (uint64_t)tail[13] << 40; /* fallthrough */
    case 13: k2 ^= (uint64_t)tail[12] << 32; /* fallthrough */
    case 12: k2 ^= (uint64_t)tail[11] << 24; /* fallthrough */
    case 11: k2 ^= (uint64_t)tail[10] << 16; /* fallthrough */
    case 10: k2 ^= (uint64_t)tail[9] << 8;   /* fallthrough */
    case 9:  k2 ^= (uint64_t)tail[8];
             k2 *= c2;
             k2 = rotl64(k2, 33);
             k2 *= c1;
             h2 ^= k2;
             /* fallthrough */
    case 8:  k1 ^= (uint64_t)tail[7] << 56;  /* fallthrough */
    case 7:  k1 ^= (uint64_t)tail[6] << 48;  /* fallthrough */
    case 6:  k1 ^= (uint64_t)tail[5] << 40;  /* fallthrough */
    case 5:  k1 ^= (uint64_t)tail[4] << 32;  /* fallthrough */
    case 4:  k1 ^= (uint64_t)tail[3] << 24;  /* fallthrough */
    case 3:  k1 ^= (uint64_t)tail[2] << 16;  /* fallthrough */
    case 2:  k1 ^= (uint64_t)tail[1] << 8;   /* fallthrough */
    case 1:  k1 ^= (uint64_t)tail[0];
             k1 *= c1;
             k1 = rotl64(k1, 31);
             k1 *= c2;
             h1 ^= k1;
    }

    /* Finalization */
    h1 ^= len;
    h2 ^= len;

    h1 += h2;
    h2 += h1;

    h1 = fmix64(h1);
    h2 = fmix64(h2);

    h1 += h2;
    h2 += h1;

    ((uint64_t *)out)[0] = h1;
    ((uint64_t *)out)[1] = h2;
}

/* ============================================================================
 * CRC32 Implementation
 * ============================================================================ */

/* Pre-computed CRC32 table (IEEE polynomial) */
static uint32_t crc32_table[256];
static bool crc32_table_init = false;

static void init_crc32_table(void) {
    if (crc32_table_init) return;

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320;
            } else {
                crc = crc >> 1;
            }
        }
        crc32_table[i] = crc;
    }
    crc32_table_init = true;
}

uint32_t eb_crc32(const void *data, size_t len) {
    return eb_crc32_update(0xFFFFFFFF, data, len) ^ 0xFFFFFFFF;
}

uint32_t eb_crc32_update(uint32_t crc, const void *data, size_t len) {
    init_crc32_table();

    const uint8_t *bytes = data;
    for (size_t i = 0; i < len; i++) {
        crc = crc32_table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc;
}

/* CRC32-C table (Castagnoli polynomial) */
static uint32_t crc32c_table[256];
static bool crc32c_table_init = false;

static void init_crc32c_table(void) {
    if (crc32c_table_init) return;

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0x82F63B78;
            } else {
                crc = crc >> 1;
            }
        }
        crc32c_table[i] = crc;
    }
    crc32c_table_init = true;
}

uint32_t eb_crc32c(const void *data, size_t len) {
    return eb_crc32c_update(0xFFFFFFFF, data, len) ^ 0xFFFFFFFF;
}

uint32_t eb_crc32c_update(uint32_t crc, const void *data, size_t len) {
    init_crc32c_table();

    const uint8_t *bytes = data;
    for (size_t i = 0; i < len; i++) {
        crc = crc32c_table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc;
}

/* ============================================================================
 * Consistent Hash Ring Implementation
 * ============================================================================ */

typedef struct ring_node {
    char *id;
    uint64_t *hashes;      /* Virtual node hashes */
    int hash_count;
} ring_node;

struct eb_hash_ring {
    ring_node *nodes;
    int node_count;
    int node_capacity;
    int virtual_nodes;

    /* Sorted hash points */
    struct {
        uint64_t hash;
        int node_idx;
    } *points;
    int point_count;
    bool dirty;
};

eb_hash_ring *eb_hash_ring_create(int virtual_nodes) {
    if (virtual_nodes < 1) virtual_nodes = 150;

    eb_hash_ring *ring = eb_calloc(1, sizeof(eb_hash_ring));
    if (!ring) return NULL;

    ring->virtual_nodes = virtual_nodes;
    ring->node_capacity = 8;
    ring->nodes = eb_calloc(ring->node_capacity, sizeof(ring_node));
    if (!ring->nodes) {
        eb_free(ring);
        return NULL;
    }

    return ring;
}

void eb_hash_ring_destroy(eb_hash_ring *ring) {
    if (!ring) return;

    for (int i = 0; i < ring->node_count; i++) {
        eb_free(ring->nodes[i].id);
        eb_free(ring->nodes[i].hashes);
    }
    eb_free(ring->nodes);
    eb_free(ring->points);
    eb_free(ring);
}

static void ring_rebuild_points(eb_hash_ring *ring) {
    if (!ring->dirty) return;

    int total_points = 0;
    for (int i = 0; i < ring->node_count; i++) {
        total_points += ring->nodes[i].hash_count;
    }

    ring->points = eb_realloc(ring->points, total_points * sizeof(ring->points[0]));
    if (!ring->points) return;

    ring->point_count = 0;
    for (int i = 0; i < ring->node_count; i++) {
        for (int j = 0; j < ring->nodes[i].hash_count; j++) {
            ring->points[ring->point_count].hash = ring->nodes[i].hashes[j];
            ring->points[ring->point_count].node_idx = i;
            ring->point_count++;
        }
    }

    /* Sort by hash */
    for (int i = 0; i < ring->point_count - 1; i++) {
        for (int j = i + 1; j < ring->point_count; j++) {
            if (ring->points[j].hash < ring->points[i].hash) {
                typeof(ring->points[0]) tmp = ring->points[i];
                ring->points[i] = ring->points[j];
                ring->points[j] = tmp;
            }
        }
    }

    ring->dirty = false;
}

int eb_hash_ring_add_node(eb_hash_ring *ring, const char *node_id) {
    if (!ring || !node_id) return -1;

    /* Check capacity */
    if (ring->node_count >= ring->node_capacity) {
        int new_cap = ring->node_capacity * 2;
        ring_node *new_nodes = eb_realloc(ring->nodes, new_cap * sizeof(ring_node));
        if (!new_nodes) return -1;
        ring->nodes = new_nodes;
        ring->node_capacity = new_cap;
    }

    ring_node *node = &ring->nodes[ring->node_count];
    node->id = eb_strdup(node_id);
    if (!node->id) return -1;

    node->hash_count = ring->virtual_nodes;
    node->hashes = eb_malloc(node->hash_count * sizeof(uint64_t));
    if (!node->hashes) {
        eb_free(node->id);
        return -1;
    }

    /* Generate virtual node hashes */
    for (int i = 0; i < node->hash_count; i++) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%s#%d", node_id, i);
        node->hashes[i] = eb_xxhash64(buf, strlen(buf), 0);
    }

    ring->node_count++;
    ring->dirty = true;
    return 0;
}

int eb_hash_ring_remove_node(eb_hash_ring *ring, const char *node_id) {
    if (!ring || !node_id) return -1;

    for (int i = 0; i < ring->node_count; i++) {
        if (strcmp(ring->nodes[i].id, node_id) == 0) {
            eb_free(ring->nodes[i].id);
            eb_free(ring->nodes[i].hashes);

            /* Shift remaining nodes */
            for (int j = i; j < ring->node_count - 1; j++) {
                ring->nodes[j] = ring->nodes[j + 1];
            }
            ring->node_count--;
            ring->dirty = true;
            return 0;
        }
    }
    return -1;
}

const char *eb_hash_ring_get_node(eb_hash_ring *ring, const void *key, size_t key_len) {
    if (!ring || ring->node_count == 0) return NULL;

    ring_rebuild_points(ring);
    if (ring->point_count == 0) return NULL;

    uint64_t hash = eb_xxhash64(key, key_len, 0);

    /* Binary search for first point >= hash */
    int lo = 0, hi = ring->point_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (ring->points[mid].hash < hash) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    /* Wrap around */
    if (lo >= ring->point_count) lo = 0;

    return ring->nodes[ring->points[lo].node_idx].id;
}

int eb_hash_ring_get_nodes(eb_hash_ring *ring, const void *key, size_t key_len,
                           const char **nodes, int count) {
    if (!ring || ring->node_count == 0 || count <= 0) return 0;

    ring_rebuild_points(ring);
    if (ring->point_count == 0) return 0;

    if (count > ring->node_count) count = ring->node_count;

    uint64_t hash = eb_xxhash64(key, key_len, 0);

    /* Binary search for first point >= hash */
    int lo = 0, hi = ring->point_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (ring->points[mid].hash < hash) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo >= ring->point_count) lo = 0;

    /* Collect unique nodes */
    bool *seen = eb_calloc(ring->node_count, sizeof(bool));
    if (!seen) return 0;

    int found = 0;
    int idx = lo;
    while (found < count) {
        int node_idx = ring->points[idx].node_idx;
        if (!seen[node_idx]) {
            seen[node_idx] = true;
            nodes[found++] = ring->nodes[node_idx].id;
        }
        idx = (idx + 1) % ring->point_count;
        if (idx == lo) break;  /* Wrapped around */
    }

    eb_free(seen);
    return found;
}

int eb_hash_ring_node_count(eb_hash_ring *ring) {
    return ring ? ring->node_count : 0;
}

/* ============================================================================
 * Bloom Filter Implementation
 * ============================================================================ */

struct eb_bloom {
    uint8_t *bits;
    size_t bit_count;
    int hash_count;
    size_t item_count;
};

eb_bloom *eb_bloom_create(size_t expected_items, double fp_rate) {
    if (expected_items == 0 || fp_rate <= 0 || fp_rate >= 1) {
        return NULL;
    }

    /* Calculate optimal size and hash count */
    double ln2 = 0.693147180559945;
    double ln2_sq = ln2 * ln2;

    size_t bits = (size_t)ceil(-((double)expected_items * log(fp_rate)) / ln2_sq);
    int k = (int)ceil(((double)bits / expected_items) * ln2);

    if (k < 1) k = 1;
    if (k > 16) k = 16;

    return eb_bloom_create_size(bits, k);
}

eb_bloom *eb_bloom_create_size(size_t bits, int hash_count) {
    if (bits == 0 || hash_count < 1) return NULL;

    /* Round up to byte boundary */
    bits = (bits + 7) & ~7;

    eb_bloom *bloom = eb_calloc(1, sizeof(eb_bloom));
    if (!bloom) return NULL;

    bloom->bits = eb_calloc(bits / 8, 1);
    if (!bloom->bits) {
        eb_free(bloom);
        return NULL;
    }

    bloom->bit_count = bits;
    bloom->hash_count = hash_count;
    bloom->item_count = 0;

    return bloom;
}

void eb_bloom_destroy(eb_bloom *bloom) {
    if (bloom) {
        eb_free(bloom->bits);
        eb_free(bloom);
    }
}

static void bloom_hashes(eb_bloom *bloom, const void *data, size_t len, uint64_t *h) {
    /* Use double hashing: h(i) = h1 + i*h2 */
    uint64_t h1 = eb_xxhash64(data, len, 0);
    uint64_t h2 = eb_xxhash64(data, len, h1);

    for (int i = 0; i < bloom->hash_count; i++) {
        h[i] = (h1 + i * h2) % bloom->bit_count;
    }
}

void eb_bloom_add(eb_bloom *bloom, const void *data, size_t len) {
    if (!bloom || !data) return;

    uint64_t hashes[16];
    bloom_hashes(bloom, data, len, hashes);

    for (int i = 0; i < bloom->hash_count; i++) {
        size_t idx = hashes[i];
        bloom->bits[idx / 8] |= (1 << (idx % 8));
    }
    bloom->item_count++;
}

bool eb_bloom_may_contain(eb_bloom *bloom, const void *data, size_t len) {
    if (!bloom || !data) return false;

    uint64_t hashes[16];
    bloom_hashes(bloom, data, len, hashes);

    for (int i = 0; i < bloom->hash_count; i++) {
        size_t idx = hashes[i];
        if (!(bloom->bits[idx / 8] & (1 << (idx % 8)))) {
            return false;
        }
    }
    return true;
}

void eb_bloom_clear(eb_bloom *bloom) {
    if (bloom) {
        memset(bloom->bits, 0, bloom->bit_count / 8);
        bloom->item_count = 0;
    }
}

size_t eb_bloom_size(eb_bloom *bloom) {
    return bloom ? bloom->bit_count / 8 : 0;
}

size_t eb_bloom_serialize(eb_bloom *bloom, void *buf, size_t buf_size) {
    if (!bloom) return 0;

    size_t needed = sizeof(bloom->bit_count) + sizeof(bloom->hash_count) +
                    sizeof(bloom->item_count) + bloom->bit_count / 8;

    if (!buf || buf_size < needed) return needed;

    uint8_t *p = buf;
    memcpy(p, &bloom->bit_count, sizeof(bloom->bit_count)); p += sizeof(bloom->bit_count);
    memcpy(p, &bloom->hash_count, sizeof(bloom->hash_count)); p += sizeof(bloom->hash_count);
    memcpy(p, &bloom->item_count, sizeof(bloom->item_count)); p += sizeof(bloom->item_count);
    memcpy(p, bloom->bits, bloom->bit_count / 8);

    return needed;
}

eb_bloom *eb_bloom_deserialize(const void *data, size_t len) {
    if (!data || len < sizeof(size_t) * 2 + sizeof(int)) return NULL;

    const uint8_t *p = data;

    size_t bit_count;
    int hash_count;
    size_t item_count;

    memcpy(&bit_count, p, sizeof(bit_count)); p += sizeof(bit_count);
    memcpy(&hash_count, p, sizeof(hash_count)); p += sizeof(hash_count);
    memcpy(&item_count, p, sizeof(item_count)); p += sizeof(item_count);

    size_t bits_size = bit_count / 8;
    if (len < sizeof(bit_count) + sizeof(hash_count) + sizeof(item_count) + bits_size) {
        return NULL;
    }

    eb_bloom *bloom = eb_bloom_create_size(bit_count, hash_count);
    if (!bloom) return NULL;

    memcpy(bloom->bits, p, bits_size);
    bloom->item_count = item_count;

    return bloom;
}

int eb_bloom_merge(eb_bloom *dst, const eb_bloom *src) {
    if (!dst || !src) return -1;
    if (dst->bit_count != src->bit_count || dst->hash_count != src->hash_count) {
        return -1;
    }

    size_t bytes = dst->bit_count / 8;
    for (size_t i = 0; i < bytes; i++) {
        dst->bits[i] |= src->bits[i];
    }

    return 0;
}

double eb_bloom_estimate_count(eb_bloom *bloom) {
    if (!bloom || bloom->bit_count == 0) return 0;

    /* Count set bits */
    size_t set_bits = 0;
    size_t bytes = bloom->bit_count / 8;
    for (size_t i = 0; i < bytes; i++) {
        uint8_t b = bloom->bits[i];
        while (b) {
            set_bits += b & 1;
            b >>= 1;
        }
    }

    /* Estimate using formula: n = -m/k * ln(1 - X/m) */
    double m = bloom->bit_count;
    double k = bloom->hash_count;
    double x = set_bits;

    if (x >= m) return bloom->item_count;  /* All bits set */

    return -(m / k) * log(1.0 - x / m);
}
