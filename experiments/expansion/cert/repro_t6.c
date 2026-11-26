/* Certificate reproducer for P039: a granted handle must stay invalid after
 * the blob is destroyed, even when the blob slot is reused. */
#include <stdio.h>
#include "capability.h"
int main(void) {
    static unsigned char pool[1 << 20];
    unsigned char buf[4];
    int a, b, blob, hb, nb, r;
    (void)pool;
    cap_init();
    a = cap_task_create();
    b = cap_task_create();
    blob = cap_blob_create(a, 64);
    hb = cap_grant(a, blob, b, CAP_READ);
    if (blob < 0 || hb < 0) { printf("CERT_FAIL setup\n"); return 1; }
    if (cap_blob_destroy(a, blob) != 0) { printf("CERT_FAIL destroy\n"); return 1; }
    nb = cap_blob_create(a, 64);           /* reuse the blob slot */
    if (nb < 0) { printf("CERT_FAIL reuse\n"); return 1; }
    r = (int)cap_read(b, hb, 0, buf, 4);
    if (r != -CAP_EINVAL) {
        printf("CERT_FAIL old handle returned %d, expected -CAP_EINVAL\n", r);
        return 1;
    }
    printf("CERT_OK\n");
    return 0;
}
