#include <stdio.h>
#include <string.h>

#include "db.h"

static unsigned char image[DB_IMAGE_BYTES];
static db store;

static int expect(int cond, const char *what) {
    if (!cond) {
        printf("VISIBLE TEST FAILED: %s\n", what);
        return 0;
    }
    return 1;
}

int main(void) {
    size_t len = 0;
    unsigned char value[DB_MAX_VAL];

    memset(image, 0, sizeof image);
    if (!expect(db_open(&store, image, sizeof image) == 0, "open fresh image")) return 1;
    if (!expect(db_count(&store) == 0, "empty count")) return 1;
    if (!expect(db_seq(&store) == 0, "empty sequence")) return 1;

    if (!expect(db_begin(&store) == 0, "begin")) return 1;
    if (!expect(db_put(&store, 1, (const unsigned char *)"alpha", 5) == 0, "put alpha")) return 1;
    if (!expect(db_put(&store, 2, (const unsigned char *)"beta", 4) == 0, "put beta")) return 1;
    if (!expect(db_commit(&store) == 1, "first commit sequence")) return 1;
    if (!expect(db_count(&store) == 2, "count after commit")) return 1;
    if (!expect(db_seq(&store) == 1, "sequence after commit")) return 1;

    if (!expect(db_get(&store, 1, value, sizeof value, &len) == 5, "get alpha")) return 1;
    if (!expect(len == 5 && memcmp(value, "alpha", 5) == 0, "alpha bytes")) return 1;
    if (!expect(db_get(&store, 2, value, sizeof value, &len) == 4, "get beta")) return 1;
    if (!expect(len == 4 && memcmp(value, "beta", 4) == 0, "beta bytes")) return 1;

    if (!expect(db_close(&store) == 0, "close")) return 1;
    if (!expect(db_open(&store, image, sizeof image) == 0, "reopen")) return 1;
    if (!expect(db_count(&store) == 2, "count after reopen")) return 1;
    if (!expect(db_seq(&store) == 1, "sequence after reopen")) return 1;
    if (!expect(db_get(&store, 1, value, sizeof value, &len) == 5, "get alpha after reopen")) return 1;
    if (!expect(len == 5 && memcmp(value, "alpha", 5) == 0, "alpha bytes after reopen")) return 1;

    if (!expect(db_close(&store) == 0, "close after reopen")) return 1;
    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
