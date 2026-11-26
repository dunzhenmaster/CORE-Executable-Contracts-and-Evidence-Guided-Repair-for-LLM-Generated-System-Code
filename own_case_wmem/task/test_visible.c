#include <stdio.h>
#include <string.h>

#include "wmem.h"

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    return 1;
}

int main(void) {
    if (wm_init() != 0) return fail("wm_init failed");

    /* one core stores, fences, and reads its own values back */
    if (wm_store(0, 3, 0xABCD1234u) != 0) return fail("wm_store failed");
    if (wm_load(0, 3) != 0xABCD1234u) return fail("a core does not observe its own store");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_mem(3) != 0xABCD1234u) return fail("the value was not published by the fence");
    if (wm_load(0, 4) != 0) return fail("a never written word is not 0");

    /* a message sent on this core can be taken back on this core */
    unsigned msg[WM_MSGWORDS] = {11, 22, 33, 44};
    unsigned out[WM_MSGWORDS] = {0, 0, 0, 0};
    if (wm_send(0, 0, msg, 3) != 0) return fail("wm_send failed");
    int n = wm_recv(0, 0, out, WM_MSGWORDS);
    if (n != 3) return fail("wm_recv did not return the message length");
    if (out[0] != 11 || out[1] != 22 || out[2] != 33) return fail("wm_recv returned the wrong payload");
    if (wm_recv(0, 0, out, WM_MSGWORDS) != 0) return fail("the slot was not released by wm_recv");

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
