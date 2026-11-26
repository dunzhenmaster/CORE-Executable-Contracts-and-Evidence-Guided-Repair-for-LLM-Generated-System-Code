/* Certificate reproducer: broadcast must wake both waiters (T4 §6.11). */
#include <stdio.h>
#include "kernel.h"
static int L, C, woke;
static void waiter(void *arg) {
    (void)arg;
    int me = k_current();
    static int ph[K_MAX_THREADS];
    if (ph[me] == 0) { int r = k_lock_acquire(L); if (r == K_PENDING) return; ph[me] = 1; }
    if (ph[me] == 1) {
        int r = k_cond_wait(C, L);
        if (r == K_PENDING) return;
        if (r == 0) { woke++; k_lock_release(L); }
        ph[me] = 2; k_exit();
    }
}
static void signaller(void *arg) {
    (void)arg;
    int me = k_current();
    static int ph[K_MAX_THREADS];
    if (ph[me] == 0) { int r = k_lock_acquire(L); if (r == K_PENDING) return; ph[me] = 1; }
    if (ph[me] == 1) { k_cond_broadcast(C); ph[me] = 2; return; }
    if (ph[me] == 2) { k_lock_release(L); k_exit(); }
}
int main(void) {
    int i;
    k_init();
    L = k_lock_create(); C = k_cond_create();
    int w1 = k_spawn(waiter, NULL);
    for (i = 0; i < 20 && k_state(w1) != K_BLOCKED; i++) k_run(1);
    int w2 = k_spawn(waiter, NULL);
    for (i = 0; i < 20 && k_state(w2) != K_BLOCKED; i++) k_run(1);
    k_spawn(signaller, NULL);
    for (i = 0; i < 80 && woke < 2; i++) k_run(1);
    printf("woke=%d (expected 2)\n", woke);
    return woke == 2 ? 0 : 1;
}
