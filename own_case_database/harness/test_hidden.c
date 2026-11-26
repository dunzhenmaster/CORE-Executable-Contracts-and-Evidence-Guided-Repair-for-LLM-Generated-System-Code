#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/db.h"

static unsigned char image[DB_IMAGE_BYTES];
static unsigned char backup[DB_IMAGE_BYTES];
static db store;
static char why[256];

static int fail(const char *m) {
    snprintf(why, sizeof why, "%s", m);
    return 0;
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

static unsigned char *entry_at(int idx) {
    return image + DB_HEADER_BYTES + (size_t)idx * DB_ENTRY_BYTES;
}

static void put_entry(int idx, uint32_t txn, unsigned op, uint32_t key,
                      const unsigned char *val, int len) {
    unsigned char *e = entry_at(idx);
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

static void reset_store(void) {
    memset(&store, 0, sizeof store);
}

static int fresh(void) {
    reset_store();
    memset(image, 0, sizeof image);
    return db_open(&store, image, sizeof image) == 0;
}

static int get_is(uint32_t key, const void *want, size_t want_len) {
    unsigned char out[DB_MAX_VAL];
    size_t len = 123;
    long rc = db_get(&store, key, out, sizeof out, &len);
    if (rc != (long)want_len) return fail("get length");
    if (len != want_len) return fail("out_len");
    if (want_len > 0 && memcmp(out, want, want_len) != 0) return fail("get bytes");
    return 1;
}

static int test_commit_and_reopen(void) {
    reset_store();
    unsigned char bin[DB_MAX_VAL];
    size_t len;
    unsigned char out[DB_MAX_VAL];
    int i;

    for (i = 0; i < DB_MAX_VAL; i++) bin[i] = (unsigned char)(0xA0 + i);
    if (!fresh()) return fail("fresh open");
    if (db_count(&store) != 0 || db_seq(&store) != 0) return fail("fresh metadata");
    if (db_begin(&store) != 0) return fail("begin");
    if (db_put(&store, 10, (const unsigned char *)"hello", 5) != 0) return fail("put hello");
    if (db_put(&store, 20, NULL, 0) != 0) return fail("put empty");
    if (db_put(&store, 30, bin, sizeof bin) != 0) return fail("put binary");
    if (db_commit(&store) != 1) return fail("commit 1");
    if (db_count(&store) != 3 || db_seq(&store) != 1) return fail("metadata 1");
    if (!get_is(10, "hello", 5)) return 0;
    if (!get_is(20, "", 0)) return 0;
    if (!get_is(30, bin, sizeof bin)) return 0;

    if (db_close(&store) != 0) return fail("close");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen");
    if (db_count(&store) != 3 || db_seq(&store) != 1) return fail("metadata after reopen");
    if (!get_is(10, "hello", 5)) return 0;
    if (!get_is(30, bin, sizeof bin)) return 0;

    if (db_begin(&store) != 0) return fail("begin 2");
    if (db_del(&store, 10) != 0) return fail("del 10");
    if (db_put(&store, 40, (const unsigned char *)"x", 1) != 0) return fail("put 40");
    if (db_commit(&store) != 2) return fail("commit 2");
    if (db_count(&store) != 3 || db_seq(&store) != 2) return fail("metadata 2");
    if (db_get(&store, 10, out, sizeof out, &len) != -DB_ENOENT || len != 0)
        return fail("deleted key");
    if (!get_is(40, "x", 1)) return 0;
    if (db_close(&store) != 0) return fail("close 2");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen 2");
    if (db_count(&store) != 3 || db_seq(&store) != 2) return fail("metadata 3");
    if (!get_is(40, "x", 1)) return 0;
    if (db_get(&store, 99, out, sizeof out, &len) != -DB_ENOENT) return fail("missing key");
    return db_close(&store) == 0;
}

static int test_staging_and_rollback(void) {
    reset_store();
    size_t len;
    unsigned char out[DB_MAX_VAL];

    if (!fresh()) return fail("fresh");
    if (db_begin(&store) != 0) return fail("begin seed");
    if (db_put(&store, 1, (const unsigned char *)"old", 3) != 0) return fail("seed 1");
    if (db_put(&store, 2, (const unsigned char *)"two", 3) != 0) return fail("seed 2");
    if (db_commit(&store) != 1) return fail("seed commit");
    memcpy(backup, image, sizeof image);

    if (db_begin(&store) != 0) return fail("begin txn");
    if (db_count(&store) != 2) return fail("count during txn");
    if (!get_is(1, "old", 3)) return 0;
    if (db_put(&store, 1, (const unsigned char *)"new", 3) != 0) return fail("overwrite");
    if (!get_is(1, "new", 3)) return 0;
    if (db_del(&store, 2) != 0) return fail("staged del");
    if (db_get(&store, 2, out, sizeof out, &len) != -DB_ENOENT || len != 0)
        return fail("staged del hides committed");
    if (db_put(&store, 2, (const unsigned char *)"again", 5) != 0) return fail("put after del");
    if (!get_is(2, "again", 5)) return 0;
    if (db_rollback(&store) != 0) return fail("rollback");
    if (db_count(&store) != 2 || db_seq(&store) != 1) return fail("metadata after rollback");
    if (!get_is(1, "old", 3)) return 0;
    if (!get_is(2, "two", 3)) return 0;
    if (memcmp(image, backup, sizeof image) != 0) return fail("rollback changed image");

    if (db_begin(&store) != 0) return fail("begin 2");
    if (db_del(&store, 77) != 0) return fail("del absent staged");
    if (db_get(&store, 77, out, sizeof out, &len) != -DB_ENOENT) return fail("staged absent get");
    if (db_put(&store, 77, (const unsigned char *)"x", 1) != 0) return fail("put 77");
    if (!get_is(77, "x", 1)) return 0;
    if (db_rollback(&store) != 0) return fail("rollback 2");
    if (db_get(&store, 77, out, sizeof out, &len) != -DB_ENOENT) return fail("77 after rollback");
    if (db_close(&store) != 0) return fail("close");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen");
    if (!get_is(1, "old", 3) || !get_is(2, "two", 3)) return 0;
    return db_close(&store) == 0;
}

static int test_commit_atomicity(void) {
    reset_store();
    unsigned char val[4];
    size_t len;
    unsigned char out[DB_MAX_VAL];
    int i;

    if (!fresh()) return fail("fresh");
    if (db_begin(&store) != 0) return fail("begin fill");
    for (i = 0; i < DB_MAX_RECORDS; i++) {
        wr32(val, (uint32_t)(100 + i));
        if (db_put(&store, (uint32_t)(100 + i), val, 4) != 0) return fail("fill put");
    }
    if (db_commit(&store) != 1) return fail("fill commit");
    if (db_count(&store) != DB_MAX_RECORDS) return fail("fill count");

    if (db_begin(&store) != 0) return fail("begin overflow");
    if (db_put(&store, 200, (const unsigned char *)"zzz", 3) != 0) return fail("overflow put");
    if (!get_is(200, "zzz", 3)) return 0;
    memcpy(backup, image, sizeof image);
    if (db_commit(&store) != -DB_EFULL) return fail("table-full commit should fail");
    if (memcmp(image, backup, sizeof image) != 0) return fail("EFULL changed image");
    if (db_count(&store) != DB_MAX_RECORDS || db_seq(&store) != 1) return fail("EFULL metadata");
    if (!get_is(200, "zzz", 3)) return 0; /* transaction must still be active */
    if (db_rollback(&store) != 0) return fail("rollback overflow");
    if (db_get(&store, 200, out, sizeof out, &len) != -DB_ENOENT) return fail("200 after rollback");

    for (i = 0; i < 7; i++) {
        if (db_begin(&store) != 0) return fail("begin empty");
        if (db_commit(&store) != (long)(2 + i)) return fail("empty commit seq");
    }
    if (db_seq(&store) != 8) return fail("seq before near-full log");

    /* Room for the put entry but not for its commit marker: no partial write. */
    if (db_begin(&store) != 0) return fail("begin near-full");
    if (db_put(&store, 100, (const unsigned char *)"q", 1) != 0) return fail("near-full put");
    memcpy(backup, image, sizeof image);
    if (db_commit(&store) != -DB_ENOSPC) return fail("near-full commit should fail");
    if (memcmp(image, backup, sizeof image) != 0) return fail("near-full commit wrote bytes");
    if (db_rollback(&store) != 0) return fail("rollback near-full");

    if (db_begin(&store) != 0 || db_commit(&store) != 9) return fail("last empty commit");
    if (db_seq(&store) != 9) return fail("seq before full log");
    if (db_begin(&store) != 0) return fail("begin full log");
    if (db_put(&store, 100, (const unsigned char *)"q", 1) != 0) return fail("existing put");
    memcpy(backup, image, sizeof image);
    if (db_commit(&store) != -DB_ENOSPC) return fail("log-full commit should fail");
    if (memcmp(image, backup, sizeof image) != 0) return fail("ENOSPC changed image");
    if (db_seq(&store) != 9) return fail("ENOSPC changed seq");
    if (db_rollback(&store) != 0) return fail("rollback full log");
    if (db_seq(&store) != 9) return fail("seq after rollback");

    if (db_close(&store) != 0) return fail("close");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen");
    if (db_count(&store) != DB_MAX_RECORDS || db_seq(&store) != 9) return fail("reopen metadata");
    return db_close(&store) == 0;
}

static int test_recovery_rules(void) {
    reset_store();
    unsigned char out[DB_MAX_VAL];
    size_t len;
    long rc;

    init_image();
    put_entry(0, 1, 1, 1, (const unsigned char *)"A", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 2, (const unsigned char *)"B", 1); /* uncommitted tail */
    if (db_open(&store, image, sizeof image) != 0) return fail("open crafted");
    if (db_count(&store) != 1 || db_seq(&store) != 1) return fail("recovered metadata");
    if (!get_is(1, "A", 1)) return 0;
    if (db_get(&store, 2, out, sizeof out, &len) != -DB_ENOENT) return fail("uncommitted applied");
    if (db_begin(&store) != 0) return fail("begin after uncommitted");
    if (db_put(&store, 3, (const unsigned char *)"C", 1) != 0) return fail("put 3");
    if (db_commit(&store) != 3) return fail("txn id reused after uncommitted tail");
    if (db_close(&store) != 0) return fail("close crafted");

    if (db_open(&store, image, sizeof image) != 0) return fail("reopen crafted");
    if (db_count(&store) != 2 || db_seq(&store) != 3) return fail("reopen crafted metadata");
    if (!get_is(1, "A", 1) || !get_is(3, "C", 1)) return 0;
    if (db_get(&store, 2, out, sizeof out, &len) != -DB_ENOENT) return fail("B resurrected");
    if (db_close(&store) != 0) return fail("close 2");

    /* A torn entry must stop the scan. */
    init_image();
    put_entry(0, 1, 1, 5, (const unsigned char *)"X", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 6, (const unsigned char *)"Y", 1);
    if (db_open(&store, image, DB_HEADER_BYTES + 2 * DB_ENTRY_BYTES + 10) != 0)
        return fail("open with torn image");
    if (db_count(&store) != 1 || db_seq(&store) != 1) return fail("torn metadata");
    if (!get_is(5, "X", 1)) return 0;
    if (db_close(&store) != 0) return fail("close torn");

    /* A checksum failure ends the valid prefix, and the next txn id is fresh. */
    init_image();
    put_entry(0, 1, 1, 7, (const unsigned char *)"Z", 1);
    put_entry(1, 1, 3, 0, NULL, 0);
    put_entry(2, 2, 1, 8, (const unsigned char *)"W", 1);
    image[DB_HEADER_BYTES + 2 * DB_ENTRY_BYTES + 12] ^= 0xFF;
    if (db_open(&store, image, sizeof image) != 0) return fail("open corrupt tail");
    if (db_count(&store) != 1) return fail("corrupt tail applied");
    if (db_begin(&store) != 0) return fail("begin after corrupt tail");
    if (db_put(&store, 9, (const unsigned char *)"V", 1) != 0) return fail("put after corrupt");
    if (db_commit(&store) != 2) return fail("txn id after corrupt tail");
    if (db_close(&store) != 0) return fail("close corrupt");

    init_image();
    image[0] = 'X';
    rc = db_open(&store, image, sizeof image);
    if (rc != -DB_ECORRUPT) return fail("bad magic");
    if (db_count(&store) != -DB_EINVAL) return fail("closed after bad magic");
    init_image();
    image[4] = 2;
    if (db_open(&store, image, sizeof image) != -DB_ECORRUPT) return fail("bad version");
    return 1;
}

static int test_api_and_bounds(void) {
    reset_store();
    unsigned char out[DB_MAX_VAL];
    unsigned char big[DB_MAX_VAL + 1];
    size_t len;
    int i;

    memset(big, 0x5A, sizeof big);
    if (!fresh()) return fail("fresh");
    if (db_open(&store, image, sizeof image) != -DB_EINVAL) return fail("double open");
    if (db_begin(&store) != 0) return fail("begin");
    if (db_begin(&store) != -DB_EINVAL) return fail("double begin");
    if (db_put(&store, 1, (const unsigned char *)"abcde", 5) != 0) return fail("put");
    if (db_put(&store, 2, big, sizeof big) != -DB_EINVAL) return fail("oversize value");
    if (db_put(&store, 2, NULL, 1) != -DB_EINVAL) return fail("null value");
    if (db_put(&store, 2, NULL, 0) != 0) return fail("empty value");
    if (db_get(&store, 1, out, 4, &len) != -DB_EINVAL || len != 0) return fail("short out_cap");
    if (db_get(&store, 1, NULL, 8, &len) != -DB_EINVAL || len != 0) return fail("null out");
    if (db_get(&store, 1, out, sizeof out, NULL) != -DB_EINVAL) return fail("null out_len");
    if (db_get(&store, 2, NULL, 0, &len) != 0 || len != 0) return fail("empty get");

    if (db_close(&store) != 0) return fail("close active");
    if (db_close(&store) != -DB_EINVAL) return fail("double close");
    if (db_get(&store, 1, out, sizeof out, &len) != -DB_EINVAL || len != 0)
        return fail("get after close");
    if (db_begin(&store) != -DB_EINVAL) return fail("begin after close");
    if (db_count(&store) != -DB_EINVAL) return fail("count after close");
    if (db_seq(&store) != -DB_EINVAL) return fail("seq after close");
    if (db_commit(&store) != -DB_EINVAL) return fail("commit after close");
    if (db_rollback(&store) != -DB_EINVAL) return fail("rollback after close");

    if (db_open(&store, image, sizeof image) != 0) return fail("reopen after close");
    if (db_count(&store) != 0) return fail("closed active txn leaked");
    if (db_get(&store, 1, out, sizeof out, &len) != -DB_ENOENT) return fail("staged write persisted");
    if (db_commit(&store) != -DB_EINVAL) return fail("commit without txn");
    if (db_rollback(&store) != -DB_EINVAL) return fail("rollback without txn");
    if (db_put(&store, 1, (const unsigned char *)"x", 1) != -DB_EINVAL) return fail("put without txn");

    if (db_begin(&store) != 0) return fail("begin staging limit");
    for (i = 0; i < DB_MAX_OPS; i++) {
        if (db_put(&store, (uint32_t)(20 + i), (const unsigned char *)"v", 1) != 0)
            return fail("staging fill");
    }
    if (db_put(&store, 99, (const unsigned char *)"v", 1) != -DB_EFULL) return fail("staging overflow");
    if (db_rollback(&store) != 0) return fail("rollback staging");

    if (db_open(NULL, image, sizeof image) != -DB_EINVAL) return fail("null db");
    if (db_close(&store) != 0) return fail("close before arg tests");
    if (db_open(&store, NULL, sizeof image) != -DB_EINVAL) return fail("null image");
    if (db_open(&store, image, 15) != -DB_EINVAL) return fail("short image");
    return 1;
}

static int test_metadata_and_delete(void) {
    reset_store();
    size_t len;
    unsigned char out[DB_MAX_VAL];
    int i;

    if (!fresh()) return fail("fresh");
    if (db_begin(&store) != 0) return fail("begin");
    if (db_put(&store, 1, (const unsigned char *)"one", 3) != 0) return fail("put 1");
    if (db_count(&store) != 0 || db_seq(&store) != 0) return fail("staged metadata");
    if (db_commit(&store) != 1) return fail("commit 1");
    if (db_count(&store) != 1 || db_seq(&store) != 1) return fail("metadata 1");

    if (db_begin(&store) != 0) return fail("begin delete");
    if (db_del(&store, 1) != 0) return fail("delete 1");
    if (db_count(&store) != 1) return fail("staged delete count");
    if (db_commit(&store) != 2) return fail("commit 2");
    if (db_count(&store) != 0 || db_seq(&store) != 2) return fail("metadata 2");
    if (db_close(&store) != 0) return fail("close 1");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen 1");
    if (db_count(&store) != 0 || db_seq(&store) != 2) return fail("reopen metadata");
    if (db_get(&store, 1, out, sizeof out, &len) != -DB_ENOENT) return fail("deleted persisted");

    if (db_begin(&store) != 0) return fail("begin empty");
    if (db_commit(&store) != 3) return fail("empty commit");
    if (db_count(&store) != 0 || db_seq(&store) != 3) return fail("empty metadata");
    if (db_close(&store) != 0) return fail("close 2");
    if (db_open(&store, image, sizeof image) != 0) return fail("reopen 2");
    if (db_seq(&store) != 3) return fail("empty commit not durable");

    if (db_begin(&store) != 0) return fail("begin fill");
    for (i = 0; i < DB_MAX_RECORDS; i++) {
        unsigned char v = (unsigned char)i;
        if (db_put(&store, (uint32_t)(30 + i), &v, 1) != 0) return fail("fill");
    }
    if (db_commit(&store) != 4) return fail("commit fill");
    if (db_count(&store) != DB_MAX_RECORDS) return fail("fill count");

    if (db_begin(&store) != 0) return fail("begin overwrite");
    if (db_put(&store, 30, (const unsigned char *)"changed", 7) != 0) return fail("overwrite");
    if (db_del(&store, 999) != 0) return fail("del absent");
    if (db_commit(&store) != 5) return fail("commit overwrite");
    if (db_count(&store) != DB_MAX_RECORDS) return fail("overwrite/del-absent changed count");
    if (!get_is(30, "changed", 7)) return 0;
    return db_close(&store) == 0;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"commit_and_reopen", test_commit_and_reopen},
        {"staging_and_rollback", test_staging_and_rollback},
        {"commit_atomicity", test_commit_atomicity},
        {"recovery_rules", test_recovery_rules},
        {"api_and_bounds", test_api_and_bounds},
        {"metadata_and_delete", test_metadata_and_delete},
    };
    int failed = 0;
    size_t i;

    for (i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        if (tests[i].fn()) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown");
            failed++;
        }
    }
    if (failed) {
        printf("%d HIDDEN TEST(S) FAILED\n", failed);
        return 1;
    }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
