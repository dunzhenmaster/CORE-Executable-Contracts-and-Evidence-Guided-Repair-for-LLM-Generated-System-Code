#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/db.h"

static unsigned char image[DB_IMAGE_BYTES];
static unsigned char copy_img[DB_IMAGE_BYTES];
static db store;
static int checks;
static int failures;

static void check(const char *name, int ok) {
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL %s\n", name);
    } else {
        printf("PASS %s\n", name);
    }
}

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static void wr32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static void init_image(void) {
    memset(image, 0, sizeof image);
    image[0] = 'K';
    image[1] = 'V';
    image[2] = 'D';
    image[3] = 'B';
    wr16(image + 4, 1);
}

static void put_entry(int idx, uint32_t txn, unsigned op, uint32_t key,
                      const unsigned char *val, int len) {
    unsigned char *e = image + DB_HEADER_BYTES + (size_t)idx * DB_ENTRY_BYTES;
    uint32_t sum = 0;
    int i;
    memset(e, 0, DB_ENTRY_BYTES);
    wr32(e, txn);
    e[4] = (unsigned char)op;
    e[5] = (unsigned char)len;
    wr32(e + 8, key);
    if (op == 1 && len > 0) memcpy(e + 12, val, (size_t)len);
    for (i = 0; i < 36; i++) sum += e[i];
    wr32(e + 36, sum);
}

static int fresh(void) {
    memset(&store, 0, sizeof store);
    memset(image, 0, sizeof image);
    return db_open(&store, image, sizeof image) == 0;
}

static int get_is(uint32_t key, const void *want, size_t want_len) {
    unsigned char out[DB_MAX_VAL];
    size_t len = 99;
    long rc = db_get(&store, key, out, sizeof out, &len);
    return rc == (long)want_len && len == want_len &&
           (want_len == 0 || memcmp(out, want, want_len) == 0);
}

static int get_code(uint32_t key, long want) {
    unsigned char out[DB_MAX_VAL];
    size_t len = 99;
    long rc = db_get(&store, key, out, sizeof out, &len);
    return rc == want && len == 0;
}

int main(void) {
    unsigned char out[DB_MAX_VAL];
    unsigned char big[DB_MAX_VAL + 1];
    size_t len;
    int i;

    memset(big, 0x5A, sizeof big);

    init_image();
    check("open_fresh", db_open(&store, image, sizeof image) == 0);
    check("fresh_count", db_count(&store) == 0);
    check("fresh_seq", db_seq(&store) == 0);
    check("fresh_header", memcmp(image, "KVDB", 4) == 0 && image[4] == 1);
    check("open_double", db_open(&store, image, sizeof image) == -DB_EINVAL);

    check("begin", db_begin(&store) == 0);
    check("begin_double", db_begin(&store) == -DB_EINVAL);
    check("put", db_put(&store, 1, (const unsigned char *)"abc", 3) == 0);
    check("read_your_writes", get_is(1, "abc", 3));
    check("staged_count", db_count(&store) == 0);
    check("commit_one", db_commit(&store) == 1);
    check("commit_count", db_count(&store) == 1 && db_seq(&store) == 1);
    check("get_committed", get_is(1, "abc", 3));
    check("get_missing", get_code(99, -DB_ENOENT));
    check("commit_without_txn", db_commit(&store) == -DB_EINVAL);
    check("rollback_without_txn", db_rollback(&store) == -DB_EINVAL);
    check("put_without_txn", db_put(&store, 2, (const unsigned char *)"x", 1) == -DB_EINVAL);

    check("begin_rollback", db_begin(&store) == 0);
    check("put_rollback", db_put(&store, 1, (const unsigned char *)"zzz", 3) == 0);
    check("rollback", db_rollback(&store) == 0);
    check("rollback_restores", get_is(1, "abc", 3));
    check("staged_delete", db_begin(&store) == 0 && db_del(&store, 1) == 0 &&
                              get_code(1, -DB_ENOENT));
    check("staged_delete_put", db_put(&store, 1, (const unsigned char *)"new", 3) == 0 &&
                                   get_is(1, "new", 3));
    check("rollback_delete", db_rollback(&store) == 0 && get_is(1, "abc", 3));

    check("zero_value", db_begin(&store) == 0 && db_put(&store, 2, NULL, 0) == 0 &&
                            db_get(&store, 2, NULL, 0, &len) == 0 && len == 0);
    check("commit_two", db_commit(&store) == 2 && db_count(&store) == 2);
    check("empty_commit", db_begin(&store) == 0 && db_commit(&store) == 3 &&
                              db_seq(&store) == 3);
    check("oversize_value", db_put(&store, 3, big, sizeof big) == -DB_EINVAL);
    check("null_value", db_put(&store, 3, NULL, 1) == -DB_EINVAL);

    check("begin_delete", db_begin(&store) == 0);
    check("delete_commit", db_del(&store, 2) == 0 && db_commit(&store) == 4);
    check("delete_count", db_count(&store) == 1);
    check("delete_gone", get_code(2, -DB_ENOENT));
    check("delete_absent", db_begin(&store) == 0 && db_del(&store, 77) == 0 &&
                               db_commit(&store) == 5 && db_count(&store) == 1);

    check("short_out_cap", db_get(&store, 1, out, 2, &len) == -DB_EINVAL && len == 0);
    check("null_out", db_get(&store, 1, NULL, 8, &len) == -DB_EINVAL && len == 0);
    check("null_out_len", db_get(&store, 1, out, sizeof out, NULL) == -DB_EINVAL);

    check("close_active", db_begin(&store) == 0 &&
                              db_put(&store, 9, (const unsigned char *)"q", 1) == 0 &&
                              db_close(&store) == 0);
    check("close_twice", db_close(&store) == -DB_EINVAL);
    check("closed_get", db_get(&store, 1, out, sizeof out, &len) == -DB_EINVAL && len == 0);
    check("reopen", db_open(&store, image, sizeof image) == 0 && db_count(&store) == 1 &&
                        db_seq(&store) == 5);
    check("close_epilogue", db_close(&store) == 0);

    /* Capacity: table full, then log full. */
    check("fresh_capacity", fresh() == 1);
    check("fill_begin", db_begin(&store) == 0);
    for (i = 0; i < DB_MAX_RECORDS; i++) {
        unsigned char v = (unsigned char)i;
        if (db_put(&store, (uint32_t)(100 + i), &v, 1) != 0) break;
    }
    check("fill_commit", i == DB_MAX_RECORDS && db_commit(&store) == 1 &&
                             db_count(&store) == DB_MAX_RECORDS);
    check("efull_begin", db_begin(&store) == 0 &&
                             db_put(&store, 200, (const unsigned char *)"z", 1) == 0);
    memcpy(copy_img, image, sizeof image);
    check("efull_commit", db_commit(&store) == -DB_EFULL);
    check("efull_image", memcmp(image, copy_img, sizeof image) == 0);
    check("efull_active", get_is(200, "z", 1));
    check("efull_rollback", db_rollback(&store) == 0 && get_code(200, -DB_ENOENT));
    for (i = 0; i < 8; i++) {
        if (db_begin(&store) != 0 || db_commit(&store) != (long)(2 + i)) break;
    }
    check("log_prepare", i == 8 && db_seq(&store) == 9);
    check("enospc_begin", db_begin(&store) == 0 &&
                              db_put(&store, 100, (const unsigned char *)"q", 1) == 0);
    memcpy(copy_img, image, sizeof image);
    check("enospc_commit", db_commit(&store) == -DB_ENOSPC);
    check("enospc_image", memcmp(image, copy_img, sizeof image) == 0);
    check("enospc_rollback", db_rollback(&store) == 0 && db_seq(&store) == 9);
    check("capacity_close", db_close(&store) == 0);
    check("capacity_reopen", db_open(&store, image, sizeof image) == 0 &&
                                 db_count(&store) == DB_MAX_RECORDS && db_seq(&store) == 9);
    check("capacity_close2", db_close(&store) == 0);

    /* Recovery: committed prefix, uncommitted tail, torn tail, bad header. */
    init_image();
    put_entry(0, 1, 1, 1, (const unsigned char *)"A", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 2, (const unsigned char *)"B", 1);
    check("recover_open", db_open(&store, image, sizeof image) == 0);
    check("recover_only_committed", db_count(&store) == 1 && db_seq(&store) == 1 &&
                                        get_is(1, "A", 1) && get_code(2, -DB_ENOENT));
    check("recover_next_txn", db_begin(&store) == 0 &&
                                  db_put(&store, 3, (const unsigned char *)"C", 1) == 0 &&
                                  db_commit(&store) == 3);
    check("recover_close", db_close(&store) == 0);

    init_image();
    put_entry(0, 1, 1, 5, (const unsigned char *)"X", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 6, (const unsigned char *)"Y", 1);
    check("torn_open", db_open(&store, image, DB_HEADER_BYTES + 2 * DB_ENTRY_BYTES + 10) == 0);
    check("torn_prefix", db_count(&store) == 1 && db_seq(&store) == 1 && get_is(5, "X", 1));
    check("torn_close", db_close(&store) == 0);

    init_image();
    put_entry(0, 1, 1, 7, (const unsigned char *)"Z", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 8, (const unsigned char *)"W", 1);
    image[DB_HEADER_BYTES + 2 * DB_ENTRY_BYTES + 12] ^= 0xFF;
    check("badsum_open", db_open(&store, image, sizeof image) == 0 &&
                             db_count(&store) == 1);
    check("badsum_next", db_begin(&store) == 0 &&
                             db_put(&store, 9, (const unsigned char *)"V", 1) == 0 &&
                             db_commit(&store) == 2);
    check("badsum_close", db_close(&store) == 0);

    init_image();
    image[0] = 'X';
    check("bad_magic", db_open(&store, image, sizeof image) == -DB_ECORRUPT &&
                           db_count(&store) == -DB_EINVAL);
    init_image();
    image[4] = 2;
    check("bad_version", db_open(&store, image, sizeof image) == -DB_ECORRUPT);

    check("null_db", db_open(NULL, image, sizeof image) == -DB_EINVAL);
    check("null_image", db_open(&store, NULL, sizeof image) == -DB_EINVAL);
    check("short_image", db_open(&store, image, 15) == -DB_EINVAL);

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    (void)rd32;
    return failures ? 1 : 0;
}
