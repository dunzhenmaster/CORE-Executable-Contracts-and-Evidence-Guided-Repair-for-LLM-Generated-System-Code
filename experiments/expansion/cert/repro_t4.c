/* Certificate reproducer: lock destroy must succeed on an idle lock and fail
 * with -K_EBUSY on a held lock (T4 contract §5.6). */
#include <stdio.h>
#include "kernel.h"
static int L;
static void holder(void *arg) { (void)arg; (void)k_lock_acquire(L); }
int main(void) {
    int r;
    k_init();
    L = k_lock_create();
    r = k_lock_destroy(L);
    printf("idle_destroy=%d (expected 0)\n", r);
    L = k_lock_create();
    k_spawn(holder, NULL);
    k_run(1);                         /* the holder acquires and stays READY */
    r = k_lock_destroy(L);
    printf("held_destroy=%d (expected %d)\n", r, -K_EBUSY);
    return 0;
}
