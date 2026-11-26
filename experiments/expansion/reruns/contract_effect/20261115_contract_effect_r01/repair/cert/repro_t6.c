/* Certificate reproducer for the doubao T6 artifacts (controller-written,
 * independent of the hidden suite). Three contract obligations:
 *   1. invalidation permanence across blob-slot reuse (contract §8)
 *   2. invalidation permanence across capability-slot reuse after revoke (§8)
 *   3. NULL pointer with len > 0 -> -CAP_EFAULT (§2.2)
 * Every call is printed before it is made, so a crash leaves a replayable prefix.
 */
#include <stdio.h>
#include "capability.h"

#define CHECK_LONG(expr, expected) do { \
    long _r = (long)(expr); \
    printf("%s -> %ld (expected %ld)\n", #expr, _r, (long)(expected)); \
    fflush(stdout); \
} while (0)

int main(void) {
    static unsigned char buf[128];
    int a, b, c, h, hb, i, made;
    long r;

    /* 1. blob-slot reuse after destroy */
    cap_init();
    a = cap_task_create();
    b = cap_task_create();
    h = cap_blob_create(a, 64);
    hb = cap_grant(a, h, b, CAP_READ);
    printf("blob-reuse setup: h=%d hb=%d\n", h, hb);
    fflush(stdout);
    if (h < 0 || hb < 0) { printf("CERT_FAIL setup\n"); return 1; }
    if (cap_blob_destroy(a, h) != 0) { printf("CERT_FAIL destroy\n"); return 1; }
    made = 0;
    for (i = 0; i < CAP_MAX_BLOBS; i++) {
        int nh = cap_blob_create(a, 32);
        if (nh < 0) break;
        made++;
    }
    printf("created %d blobs after destroy (blob table slots reused)\n", made);
    fflush(stdout);
    printf("about to read through the destroyed owner handle %d\n", h);
    fflush(stdout);
    r = cap_read(a, h, 0, buf, 1);
    printf("owner old handle read -> %ld (expected %d)\n", r, -CAP_EINVAL);
    fflush(stdout);
    printf("about to read through the destroyed other-task handle %d\n", hb);
    fflush(stdout);
    r = cap_read(b, hb, 0, buf, 1);
    printf("other-task old handle read -> %ld (expected %d)\n", r, -CAP_EINVAL);
    fflush(stdout);

    /* 2. capability-slot reuse after revoke */
    cap_init();
    a = cap_task_create();
    b = cap_task_create();
    c = cap_task_create();
    h = cap_blob_create(a, 32);
    hb = cap_grant(a, h, b, (CAP_READ | CAP_WRITE | CAP_GRANT));
    printf("revoke-reuse setup: h=%d hb=%d\n", h, hb);
    fflush(stdout);
    if (h < 0 || hb < 0) { printf("CERT_FAIL setup2\n"); return 1; }
    if (cap_revoke(a, h) != 0) { printf("CERT_FAIL revoke\n"); return 1; }
    int again = cap_grant(a, h, b, CAP_READ);
    printf("capability slot reused after revoke: again=%d\n", again);
    fflush(stdout);
    printf("about to read through the revoked handle %d\n", hb);
    fflush(stdout);
    r = cap_read(b, hb, 0, buf, 1);
    printf("revoked handle read -> %ld (expected %d)\n", r, -CAP_EINVAL);
    fflush(stdout);
    printf("about to revoke the already-revoked handle %d\n", hb);
    fflush(stdout);
    r = cap_revoke(b, hb);
    printf("revoked handle revoke -> %ld (expected %d)\n", r, -CAP_EINVAL);
    fflush(stdout);

    /* 3. NULL pointer with length > 0 */
    cap_init();
    a = cap_task_create();
    h = cap_blob_create(a, 16);
    printf("null-arg setup: h=%d\n", h);
    fflush(stdout);
    printf("about to call cap_write(h, 0, NULL, 4) (expected %d)\n", -CAP_EFAULT);
    fflush(stdout);
    CHECK_LONG(cap_write(a, h, 0, NULL, 4), -CAP_EFAULT);
    printf("about to call cap_read(h, 0, NULL, 4) (expected %d)\n", -CAP_EFAULT);
    fflush(stdout);
    CHECK_LONG(cap_read(a, h, 0, NULL, 4), -CAP_EFAULT);
    printf("CERT_DONE\n");
    return 0;
}
