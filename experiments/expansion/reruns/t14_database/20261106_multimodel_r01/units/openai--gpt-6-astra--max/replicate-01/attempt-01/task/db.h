#ifndef DB_H
#define DB_H

#include <stddef.h>
#include <stdint.h>

/*
 * Tiny single-file transactional key/value store.
 *
 * A database is a fixed-capacity table of records (uint32 key -> byte string).
 * Mutations happen inside a transaction: db_begin(), then db_put()/db_del(),
 * then either db_commit() or db_rollback(). A committed transaction is appended
 * to the caller-provided image as a sequence of log entries; db_open() rebuilds
 * the table from that image.
 *
 * Image layout (little-endian, all offsets in bytes)
 * --------------------------------------------------
 * Header, 16 bytes:
 *   0..3   magic "KVDB"
 *   4..5   version, currently 1
 *   6..15  zero
 *
 * Entry, 48 bytes:
 *   0..3   transaction id (>= 1)
 *   4      op: 1 = put, 2 = delete, 3 = commit
 *   5      value length (0 for delete and commit; <= DB_MAX_VAL for put)
 *   6..7   zero
 *   8..11  key
 *   12..35 value bytes (zero padded)
 *   36..39 checksum = sum of bytes 0..35, modulo 2^32
 *   40..47 zero
 *
 * A freshly created image is all zero. db_open() initialises the header when the
 * image is zero and otherwise validates it. Log entries are appended in
 * transaction order, and a commit entry terminates the transaction.
 */

#define DB_MAX_RECORDS 12
#define DB_MAX_VAL     24
#define DB_MAX_OPS     12
#define DB_IMAGE_BYTES 1024
#define DB_HEADER_BYTES 16
#define DB_ENTRY_BYTES 48
#define DB_STATE_BYTES 4096

#define DB_EINVAL   1
#define DB_ENOENT   2
#define DB_EFULL    3
#define DB_ENOSPC   4
#define DB_ECORRUPT 5

/* Opaque database state. The caller allocates it; its bytes are private. */
typedef struct db {
    unsigned char opaque[DB_STATE_BYTES];
} db;

/* Open `d` on the caller's image. Returns 0, or a negative -DB_* code. */
int db_open(db *d, unsigned char *image, size_t image_len);

/* Close the database, discarding any active transaction. Returns 0. */
int db_close(db *d);

/* Start a transaction. Returns 0, or a negative -DB_* code. */
int db_begin(db *d);

/* Stage a put of `len` bytes (`len` <= DB_MAX_VAL). Returns 0 or -DB_*. */
int db_put(db *d, uint32_t key, const unsigned char *val, size_t len);

/* Stage a delete of `key`. Returns 0 or -DB_*. */
int db_del(db *d, uint32_t key);

/* Read the value visible to the current transaction. Returns the value length,
 * or a negative -DB_* code. `*out_len` is always written. */
long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap, size_t *out_len);

/* Number of committed records, or -DB_*. */
long db_count(db *d);

/* Sequence number of the last committed transaction, or 0 if none, or -DB_*. */
long db_seq(db *d);

/* Commit the active transaction. Returns its sequence number (>= 1) or -DB_*. */
long db_commit(db *d);

/* Discard the active transaction. Returns 0 or -DB_*. */
int db_rollback(db *d);

#endif /* DB_H */
