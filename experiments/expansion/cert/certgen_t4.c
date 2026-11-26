/* Certificate reproducer for the T4 condvar handoff obligation.
 * Two waiters on a cond; a signaller holds the lock and signals; a nuisance
 * queues while the lock is held.  Contract: the signalled (oldest) waiter must
 * own the lock next, not the nuisance.  Prints CERT_OK / CERT_FAIL. */
#include <stdio.h>
#include "kernel.h"

static int L, C, owner_ok = 1, waiter_done, signal_sent;
static int phase[K_MAX_THREADS];

static void waiter(void *arg) {
    (void)arg;
    int me = k_current();
    if (phase[me] == 0) {
        int r = k_lock_acquire(L);
        if (r == K_PENDING) return;
        if (r != 0) { owner_ok = 0; k_exit(); return; }
        phase[me] = 1;
    }
    if (phase[me] == 1) {
        int r = k_cond_wait(C, L);
        if (r == K_PENDING) return;
        if (r != 0) { owner_ok = 0; k_exit(); return; }
        if (k_lock_owner(L) != me) owner_ok = 0;
        waiter_done = 1;
        k_lock_release(L);
        k_exit();
    }
}

static void signaller(void *arg) {
    (void)arg;
    int me = k_current();
    if (phase[me] == 0) {
        int r = k_lock_acquire(L);
        if (r == K_PENDING) return;
        if (r != 0) { owner_ok = 0; k_exit(); return; }
        phase[me] = 1;
        return;                       /* hold the lock for one step */
    }
    if (phase[me] == 1) { k_cond_signal(C); signal_sent = 1; phase[me] = 2; return; }
    if (phase[me] == 2) { k_lock_release(L); k_exit(); }
}

static void nuisance(void *arg) {
    (void)arg;
    int me = k_current();
    if (phase[me] == 0) {
        int r = k_lock_acquire(L);
        if (r == K_PENDING) { phase[me] = 1; return; }
        if (r == 0) { phase[me] = 2; k_lock_release(L); k_exit(); }
    }
    if (phase[me] == 2) k_exit();
}

int main(void) {
    int w, s, n, i;
    k_init();
    L = k_lock_create();
    C = k_cond_create();
    if (L < 0 || C < 0) { printf("CERT_FAIL create\n"); return 1; }
    w = k_spawn(waiter, NULL);
    for (i = 0; i < 20 && k_state(w) != K_BLOCKED; i++) k_run(1);
    if (k_state(w) != K_BLOCKED) { printf("CERT_FAIL waiter did not wait\n"); return 1; }
    s = k_spawn(signaller, NULL);
    k_run(1);
    n = k_spawn(nuisance, NULL);
    k_run(1);
    for (i = 0; i < 20 && !signal_sent; i++) k_run(1);
    if (!signal_sent) { printf("CERT_FAIL signal not sent\n"); return 1; }
    /* contract: the signalled waiter stays BLOCKED until it owns the lock */
    if (k_state(w) != K_BLOCKED) {
        printf("CERT_FAIL waiter state after signal = %d, expected BLOCKED (owner=%d, w=%d, s=%d, n=%d)\n",
               k_state(w), k_lock_owner(L), w, s, n);
        for (int q = 0; q < K_MAX_THREADS; q++) printf("  t%d state=%d\n", q, k_state(q));
        return 1;
    }
    for (i = 0; i < 50 && k_state(s) != K_EXITED; i++) k_run(1);
    for (i = 0; i < 50 && !waiter_done; i++) k_run(1);
    if (!owner_ok || !waiter_done) {
        printf("CERT_FAIL signalled waiter did not own the lock (owner=%d, done=%d)\n",
               k_lock_owner(L), waiter_done);
        return 1;
    }
    printf("CERT_OK\n");
    return 0;
}
