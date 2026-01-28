/*
 * EBLite - Hash Functions
 *
 * Provides high-quality hash functions for various use cases:
 * - FNV-1a: General purpose, good distribution
 * - xxHash: High performance for large data
 * - MurmurHash3: Good for hash tables
 * - CRC32: For checksums
 */

#ifndef EBLITE_CORE_HASH_H
#define EBLITE_CORE_HASH_H

#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * FNV-1a Hash
 *
 * Simple, fast hash with good distribution. Good for small keys.
 * ============================================================================ */

/* 32-bit FNV-1a */
uint32_t eb_fnv1a_32(const void *data, size_t len);

/* 64-bit FNV-1a */
uint64_t eb_fnv1a_64(const void *data, size_t len);

/* String hash (null-terminated) */
uint64_t eb_hash_string(const char *str);

/* Integer hash */
uint64_t eb_hash_int(int64_t value);

/* Pointer hash */
uint64_t eb_hash_ptr(const void *ptr);

/* ============================================================================
 * xxHash
 *
 * Extremely fast hash, excellent for large data. Uses SIMD when available.
 * ============================================================================ */

/* 32-bit xxHash */
uint32_t eb_xxhash32(const void *data, size_t len, uint32_t seed);

/* 64-bit xxHash */
uint64_t eb_xxhash64(const void *data, size_t len, uint64_t seed);

/* Streaming xxHash64 */
typedef struct eb_xxhash64_state eb_xxhash64_state;

eb_xxhash64_state *eb_xxhash64_create(uint64_t seed);
void eb_xxhash64_reset(eb_xxhash64_state *state, uint64_t seed);
void eb_xxhash64_update(eb_xxhash64_state *state, const void *data, size_t len);
uint64_t eb_xxhash64_digest(eb_xxhash64_state *state);
void eb_xxhash64_destroy(eb_xxhash64_state *state);

/* ============================================================================
 * MurmurHash3
 *
 * Good hash for hash tables with excellent avalanche effect.
 * ============================================================================ */

/* 32-bit MurmurHash3 */
uint32_t eb_murmur3_32(const void *data, size_t len, uint32_t seed);

/* 128-bit MurmurHash3 (x64) */
void eb_murmur3_128(const void *data, size_t len, uint32_t seed, void *out);

/* ============================================================================
 * CRC32
 *
 * For checksums and data integrity verification.
 * ============================================================================ */

/* CRC32 (IEEE polynomial) */
uint32_t eb_crc32(const void *data, size_t len);

/* CRC32 with initial value (for streaming) */
uint32_t eb_crc32_update(uint32_t crc, const void *data, size_t len);

/* CRC32-C (Castagnoli polynomial, hardware accelerated) */
uint32_t eb_crc32c(const void *data, size_t len);
uint32_t eb_crc32c_update(uint32_t crc, const void *data, size_t len);

/* ============================================================================
 * Hash Combine
 *
 * Combine multiple hash values.
 * ============================================================================ */

/* Combine two 64-bit hashes */
static inline uint64_t eb_hash_combine(uint64_t h1, uint64_t h2) {
    /* Based on boost::hash_combine */
    h1 ^= h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2);
    return h1;
}

/* Combine hash with integer */
static inline uint64_t eb_hash_combine_int(uint64_t h, int64_t value) {
    return eb_hash_combine(h, eb_hash_int(value));
}

/* ============================================================================
 * Consistent Hashing
 *
 * For distributed systems and sharding.
 * ============================================================================ */

/* Consistent hash ring */
typedef struct eb_hash_ring eb_hash_ring;

/* Create hash ring with virtual nodes */
eb_hash_ring *eb_hash_ring_create(int virtual_nodes);

/* Destroy hash ring */
void eb_hash_ring_destroy(eb_hash_ring *ring);

/* Add node to ring */
int eb_hash_ring_add_node(eb_hash_ring *ring, const char *node_id);

/* Remove node from ring */
int eb_hash_ring_remove_node(eb_hash_ring *ring, const char *node_id);

/* Get node for key */
const char *eb_hash_ring_get_node(eb_hash_ring *ring, const void *key, size_t key_len);

/* Get N nodes for key (for replication) */
int eb_hash_ring_get_nodes(eb_hash_ring *ring, const void *key, size_t key_len,
                           const char **nodes, int count);

/* Get node count */
int eb_hash_ring_node_count(eb_hash_ring *ring);

/* ============================================================================
 * Bloom Filter
 *
 * Space-efficient probabilistic data structure for membership testing.
 * ============================================================================ */

typedef struct eb_bloom eb_bloom;

/* Create bloom filter with expected items and false positive rate */
eb_bloom *eb_bloom_create(size_t expected_items, double fp_rate);

/* Create bloom filter with specific size and hash count */
eb_bloom *eb_bloom_create_size(size_t bits, int hash_count);

/* Destroy bloom filter */
void eb_bloom_destroy(eb_bloom *bloom);

/* Add item to bloom filter */
void eb_bloom_add(eb_bloom *bloom, const void *data, size_t len);

/* Check if item might be in bloom filter */
bool eb_bloom_may_contain(eb_bloom *bloom, const void *data, size_t len);

/* Clear bloom filter */
void eb_bloom_clear(eb_bloom *bloom);

/* Get bloom filter size in bytes */
size_t eb_bloom_size(eb_bloom *bloom);

/* Serialize bloom filter */
size_t eb_bloom_serialize(eb_bloom *bloom, void *buf, size_t buf_size);

/* Deserialize bloom filter */
eb_bloom *eb_bloom_deserialize(const void *data, size_t len);

/* Merge two bloom filters (OR) */
int eb_bloom_merge(eb_bloom *dst, const eb_bloom *src);

/* Estimate number of items in bloom filter */
double eb_bloom_estimate_count(eb_bloom *bloom);

#endif /* EBLITE_CORE_HASH_H */
