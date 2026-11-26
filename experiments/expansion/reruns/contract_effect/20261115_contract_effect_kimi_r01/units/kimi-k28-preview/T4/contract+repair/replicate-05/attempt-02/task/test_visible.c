#include <stdio.h>
#include <string.h>

#include "kernel.h"

static int counter;
static int lock;
static int exited;

typedef struct {
    int steps;
} worker_state;

static void worker(void *arg) {
    worker_state *st = (worker_state *)arg;

    if (st->steps == 0) {
        int r = k_lock_acquire(lock);
        if (r != 0) { /* still blocked: come back later */
            if (r < 0) { k_exit(); }
            return;
        }
        counter++;
        (void)k_lock_release(lock);
    }
    st->steps++;
    if (st->steps >= 3) {
        exited++;
        k_exit();
    }
}

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    static worker_state state_a, state_b;

    k_init();

    lock = k_lock_create();
    if (lock == K_HANDLE_NONE) return fail("k_lock_create failed");

    int a = k_spawn(worker, &state_a);
    int b = k_spawn(worker, &state_b);
    if (a == K_TID_NONE || b == K_TID_NONE) return fail("k_spawn failed");
    if (a == b) return fail("k_spawn returned the same tid twice");

    if (k_run(100) <= 0) return fail("k_run executed no steps");

    if (counter != 2) return fail("both threads did not increment the counter under the lock");
    if (exited != 2) return fail("both threads did not finish");
    if (k_state(a) != K_EXITED || k_state(b) != K_EXITED) return fail("the threads did not exit");
    if (k_lock_owner(lock) != K_TID_NONE) return fail("the lock is still owned after both threads exited");
    if (k_current() != K_TID_NONE) return fail("k_current outside a step is not K_TID_NONE");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
