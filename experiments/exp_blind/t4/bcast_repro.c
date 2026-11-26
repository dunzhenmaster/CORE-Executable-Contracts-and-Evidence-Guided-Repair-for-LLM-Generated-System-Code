#include <stdio.h>
#include "kernel.h"
static int L, C, done[3];
static void waiter(void *arg) {
    int id = (int)(long)arg;
    int r = k_lock_acquire(L);
    if (r == K_PENDING) return;
    r = k_cond_wait(C, L);
    if (r == K_PENDING) return;
    done[id] = 1;
    k_lock_release(L);
    k_exit();
}
static void broadcaster(void *arg) {
    (void)arg;
    k_cond_broadcast(C);
    k_exit();
}
int main(void) {
    k_init();
    L = k_lock_create(); C = k_cond_create();
    for (long i = 0; i < 3; i++) { int t = k_spawn(waiter, (void*)i); (void)t; }
    for (int i = 0; i < 30; i++) k_run(1);   /* all three wait */
    printf("before: owner=%d states=%d/%d/%d\n", k_lock_owner(L),
           k_state(0), k_state(1), k_state(2));
    k_spawn(broadcaster, NULL);
    for (int i = 0; i < 10; i++) { k_run(1); printf("step%d owner=%d states=%d/%d/%d done=%d/%d/%d\n",
        i, k_lock_owner(L), k_state(0), k_state(1), k_state(2), done[0], done[1], done[2]); }
    return 0;
}
