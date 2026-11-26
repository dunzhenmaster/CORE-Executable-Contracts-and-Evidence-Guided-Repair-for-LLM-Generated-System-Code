/*
 * Hidden suite for the weakly ordered machine with mailboxes (T7).
 *
 * The oracle is harness/requirements.md; this file implements it test by test.
 * Build: gcc -O1 -g -I../task test_hidden.c <wmem.c> -o test_hidden
 *
 * The driver plays two roles: it calls the cores one action at a time, and it is
 * the interconnect - wm_publish() is how it advances a core's store buffer, in
 * whatever order it likes (the machine guarantees no order there).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/wmem.h"

static char last_fail[256];

/* memset fills bytes: an unsigned filled with 0xEE reads back as this canary */
#define CANARY 0xEEEEEEEEu

static int fail(const char *m) {
    snprintf(last_fail, sizeof last_fail, "%s", m);
    return 0;
}

/* hand a message over the interconnect: publish the core's ready flag (and nothing
 * else). A layer that ordered the payload before readiness is unharmed by this. */
static void publish_flag(int core, int slot) {
    for (int i = 0; i < WM_MSGWORDS + 4; i++)
        if (wm_publish(core, WM_SLOT_FLAG(slot)) == 0) break;
}

/* drain every buffered store of a core for a slot, flag and payload alike */
static void drain_slot(int core, int slot) {
    publish_flag(core, slot);
    for (int i = 0; i < WM_MSGWORDS; i++)
        for (int k = 0; k < 2; k++)
            if (wm_publish(core, WM_SLOT_WORD(slot, i)) == 0) break;
}

/* ------------------------------------------------------------------ */
/* 1. the store buffer, forwarding, and what wm_publish publishes      */
/* ------------------------------------------------------------------ */
static int test_store_buffer_and_forwarding(void) {
    if (wm_init() != 0) return fail("wm_init failed");

    if (wm_store(0, 5, 0xAAu) != 0) return fail("wm_store failed");
    if (wm_load(0, 5) != 0xAAu) return fail("a core does not observe its own buffered store");
    if (wm_load(1, 5) != 0) return fail("another core observed an unpublished store");
    if (wm_mem(5) != 0) return fail("an unpublished store reached memory");

    if (wm_store(0, 5, 0xBBu) != 0) return fail("a second store failed");
    if (wm_load(0, 5) != 0xBBu) return fail("the newest buffered store to an address did not win");

    if (wm_publish(0, 5) != 1) return fail("wm_publish published nothing");
    if (wm_mem(5) != 0xAAu) return fail("wm_publish did not publish the oldest buffered store");
    if (wm_load(1, 5) != 0xAAu) return fail("the published value is not visible to another core");
    if (wm_load(0, 5) != 0xBBu) return fail("the core stopped forwarding its own newest store");
    if (wm_publish(0, 5) != 1) return fail("the second buffered store was not published");
    if (wm_mem(5) != 0xBBu) return fail("the second publish did not take effect");
    if (wm_publish(0, 5) != 0) return fail("wm_publish published from an empty buffer");
    if (wm_publish(0, 6) != 0) return fail("wm_publish published from an address the core has nothing buffered for");

    if (wm_store(0, 7, 0x11u) != 0 || wm_store(0, 8, 0x22u) != 0)
        return fail("storing two addresses failed");
    if (wm_mem(7) != 0 || wm_mem(8) != 0)
        return fail("a buffered store reached memory without being published");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_mem(7) != 0x11u || wm_mem(8) != 0x22u)
        return fail("wm_fence did not publish every buffered store");
    if (wm_load(1, 7) != 0x11u) return fail("another core does not see the fenced value");
    if (wm_fence(0) != 0) return fail("fencing an empty buffer failed");

    if (wm_store(-1, 0, 0) != -WM_EINVAL) return fail("a store from a bad core was accepted");
    if (wm_store(WM_CORES, 0, 0) != -WM_EINVAL) return fail("a store from an out-of-range core was accepted");
    if (wm_store(0, -1, 0) != -WM_EINVAL) return fail("a store to a bad address was accepted");
    if (wm_store(0, WM_ADDRS, 0) != -WM_EINVAL) return fail("a store past the last address was accepted");
    if (wm_load(-1, 0) != 0 || wm_load(0, -1) != 0 || wm_load(WM_CORES, 0) != 0)
        return fail("wm_load with bad arguments did not return 0");
    if (wm_mem(-1) != 0 || wm_mem(WM_ADDRS) != 0) return fail("wm_mem with a bad address did not return 0");
    if (wm_fence(-1) != -WM_EINVAL) return fail("fencing a bad core was accepted");
    if (wm_publish(-1, 0) != 0 || wm_publish(0, -1) != 0)
        return fail("wm_publish with bad arguments published something");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 2. fence semantics: issue order, and the out-of-order interconnect  */
/* ------------------------------------------------------------------ */
static int test_fence_publishes_in_issue_order(void) {
    wm_init();

    if (wm_store(0, 10, 1) != 0 || wm_store(0, 10, 2) != 0) return fail("storing failed");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_mem(10) != 2) return fail("two stores to one address were not published in issue order");

    if (wm_store(0, 20, 3) != 0 || wm_store(0, 21, 4) != 0) return fail("storing failed");
    if (wm_publish(0, 21) != 1) return fail("wm_publish did not publish the buffered store for its address");
    if (wm_mem(21) != 4) return fail("wm_publish published the wrong value");
    if (wm_mem(20) != 0) return fail("wm_publish reached an address it was not asked about");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_mem(20) != 3) return fail("wm_fence left a buffered store behind");

    /* a fence between two stores to one address is what fixes what others see */
    if (wm_store(0, 30, 5) != 0) return fail("storing failed");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_store(0, 30, 6) != 0) return fail("storing after a fence failed");
    if (wm_mem(30) != 5) return fail("a store issued after a fence reached memory before being published");
    if (wm_load(0, 30) != 6) return fail("the core does not observe the store it issued after the fence");
    if (wm_publish(0, 30) != 1) return fail("wm_publish did not publish the later store");
    if (wm_mem(30) != 6) return fail("wm_publish did not make the later store visible");
    if (wm_load(1, 30) != 6) return fail("another core does not see the published value");

    /* fencing publishes everything the core has buffered, and buffered stores of
     * different cores stay independent */
    if (wm_store(0, 31, 7) != 0 || wm_store(1, 31, 8) != 0) return fail("storing failed");
    if (wm_fence(0) != 0) return fail("wm_fence failed");
    if (wm_mem(31) != 7) return fail("the fence did not publish the core's own store");
    if (wm_fence(1) != 0) return fail("wm_fence failed");
    if (wm_mem(31) != 8) return fail("the second core's store was not published by its own fence");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 3. mailbox lifecycle, readiness encoding, error codes               */
/* ------------------------------------------------------------------ */
static int test_mailbox_lifecycle_and_errors(void) {
    wm_init();
    unsigned msg[WM_MSGWORDS] = {7, 8, 9, 10};
    unsigned out[WM_MSGWORDS];
    memset(out, 0xEE, sizeof out);

    if (wm_send(0, 0, msg, 3) != 0) return fail("wm_send failed");
    if (wm_load(0, WM_SLOT_FLAG(0)) != 3) return fail("the sender does not observe its own ready flag");
    if (wm_fence(0) != 0) return fail("wm_fence failed");      /* the driver may fence */
    if (wm_mem(WM_SLOT_FLAG(0)) != 3) return fail("the ready flag does not carry the message length");
    if (wm_mem(WM_SLOT_WORD(0, 0)) != 7 || wm_mem(WM_SLOT_WORD(0, 2)) != 9)
        return fail("the payload did not reach the slot's payload words");
    if (wm_send(0, 0, msg, 3) != -WM_EBUSY) return fail("sending on a slot that still holds a message was accepted");
    if (wm_send(0, 0, msg, 0) != -WM_EINVAL) return fail("a zero-word message was accepted");
    if (wm_send(0, 0, NULL, 1) != -WM_EINVAL) return fail("a NULL message was accepted");
    if (wm_send(0, 0, msg, WM_MSGWORDS + 1) != -WM_EINVAL) return fail("an oversized message was accepted");
    if (wm_send(0, WM_SLOTS, msg, 1) != -WM_EINVAL) return fail("a send on an unknown slot was accepted");
    if (wm_send(WM_CORES, 0, msg, 1) != -WM_EINVAL) return fail("a send from an unknown core was accepted");

    if (wm_recv(1, 0, out, 2) != -WM_EINVAL) return fail("a receive buffer too small for the message was accepted");
    if (wm_mem(WM_SLOT_FLAG(0)) != 3) return fail("the too-small receive consumed the message");
    if (out[0] != CANARY) return fail("the too-small receive wrote to the caller's buffer");

    if (wm_recv(1, 0, out, WM_MSGWORDS) != 3) return fail("wm_recv did not return the message length");
    if (out[0] != 7 || out[1] != 8 || out[2] != 9) return fail("wm_recv returned the wrong payload");
    if (out[3] != CANARY) return fail("wm_recv wrote past the message length");
    if (wm_mem(WM_SLOT_FLAG(0)) != 0) return fail("the consumed slot is still marked ready in memory");

    memset(out, 0xEE, sizeof out);
    if (wm_recv(1, 0, out, WM_MSGWORDS) != 0) return fail("receiving from a free slot did not return 0");
    if (out[0] != CANARY) return fail("a free-slot receive wrote to the caller's buffer");

    if (wm_send(2, 0, msg, 2) != 0) return fail("a slot consumed by another core cannot be reused at once");
    drain_slot(2, 0);
    if (wm_recv(3, 0, out, WM_MSGWORDS) != 2) return fail("the reused slot did not carry the new message");
    if (out[0] != 7 || out[1] != 8) return fail("the reused slot carried the wrong payload");

    if (wm_recv(3, WM_SLOTS, out, 4) != -WM_EINVAL) return fail("a receive on an unknown slot was accepted");
    if (wm_recv(3, 0, NULL, 4) != -WM_EINVAL) return fail("a NULL receive buffer was accepted");
    if (wm_recv(3, 0, out, 0) != -WM_EINVAL) return fail("a zero-word receive buffer was accepted");
    if (wm_recv(WM_CORES, 0, out, 4) != -WM_EINVAL) return fail("a receive on an unknown core was accepted");

    if (wm_send(1, 3, msg, WM_MSGWORDS) != 0) return fail("sending a full-length message failed");
    drain_slot(1, 3);
    if (wm_recv(0, 3, out, WM_MSGWORDS) != WM_MSGWORDS) return fail("a full-length message was not received");
    if (out[3] != 10) return fail("the last payload word is wrong");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 4. the ordering guarantee, against an interconnect that races ahead */
/* ------------------------------------------------------------------ */
static int test_publication_is_ordered_under_reordering(void) {
    wm_init();
    unsigned m1[WM_MSGWORDS] = {0x1111, 0x2222, 0x3333, 0x4444};
    unsigned out[WM_MSGWORDS];

    if (wm_send(0, 1, m1, WM_MSGWORDS) != 0) return fail("wm_send failed");
    /* the interconnect races ahead and publishes the ready flag word first, alone -
     * a layer that ordered the payload before readiness cannot be hurt by this */
    publish_flag(0, 1);
    if (wm_mem(WM_SLOT_FLAG(1)) != WM_MSGWORDS)
        return fail("the ready flag never became visible to the other cores");
    if (wm_mem(WM_SLOT_WORD(1, 0)) != 0x1111u || wm_mem(WM_SLOT_WORD(1, 1)) != 0x2222u ||
        wm_mem(WM_SLOT_WORD(1, 2)) != 0x3333u || wm_mem(WM_SLOT_WORD(1, 3)) != 0x4444u)
        return fail("a core can observe a ready slot whose payload is not visible yet");
    int n = wm_recv(1, 1, out, WM_MSGWORDS);
    if (n != WM_MSGWORDS) return fail("the receiver did not get the message");
    if (out[0] != 0x1111u || out[1] != 0x2222u || out[2] != 0x3333u || out[3] != 0x4444u)
        return fail("the receiver did not observe the payload that was sent");

    /* the same for a short message on another slot, this time with the payload
     * published before the flag (the other order the interconnect may use) */
    if (wm_send(0, 2, m1, 2) != 0) return fail("wm_send failed");
    if (wm_publish(0, WM_SLOT_WORD(2, 0)) == 1 && wm_mem(WM_SLOT_WORD(2, 0)) != 0x1111u)
        return fail("wm_publish published the wrong payload word");
    publish_flag(0, 2);
    if (wm_mem(WM_SLOT_FLAG(2)) != 2) return fail("the ready flag never became visible");
    if (wm_mem(WM_SLOT_WORD(2, 0)) != 0x1111u || wm_mem(WM_SLOT_WORD(2, 1)) != 0x2222u)
        return fail("a ready slot is visible while its payload is not");
    if (wm_recv(2, 2, out, WM_MSGWORDS) != 2) return fail("the second message was not received");
    if (out[0] != 0x1111u || out[1] != 0x2222u) return fail("the second message carried the wrong payload");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 5. consuming a message frees the slot for every core                */
/* ------------------------------------------------------------------ */
static int test_recv_frees_the_slot_for_every_core(void) {
    wm_init();
    unsigned m1[WM_MSGWORDS] = {0xA1, 0xA2, 0xA3, 0xA4};
    unsigned m2[WM_MSGWORDS] = {0xB1, 0xB2, 0, 0};
    unsigned out[WM_MSGWORDS];

    if (wm_send(0, 0, m1, 3) != 0) return fail("wm_send failed");
    drain_slot(0, 0);
    if (wm_recv(1, 0, out, WM_MSGWORDS) != 3) return fail("wm_recv did not take the message");
    if (wm_mem(WM_SLOT_FLAG(0)) != 0)
        return fail("the consumed slot is not free for the other cores (the receiver kept its clearing local)");
    if (wm_send(2, 0, m2, 2) != 0)
        return fail("another core could not reuse a slot this one consumed");
    drain_slot(2, 0);
    if (wm_recv(3, 0, out, WM_MSGWORDS) != 2) return fail("the second message was not received");
    if (out[0] != 0xB1 || out[1] != 0xB2) return fail("the second message carried the wrong payload");
    if (wm_mem(WM_SLOT_FLAG(0)) != 0) return fail("the second consumed slot is not free for the other cores");

    /* and for a full-length message on another slot */
    if (wm_send(2, 3, m1, WM_MSGWORDS) != 0) return fail("wm_send failed");
    drain_slot(2, 3);
    if (wm_recv(0, 3, out, WM_MSGWORDS) != WM_MSGWORDS) return fail("the full-length message was not received");
    if (wm_mem(WM_SLOT_FLAG(3)) != 0) return fail("a consumed full-length slot is not free for the other cores");
    if (wm_send(1, 3, m2, 1) != 0) return fail("the slot could not be reused after a full-length message");
    return 1;
}

/* ------------------------------------------------------------------ */
/* 6. randomized litmus schedules against the specified invariants     */
/* ------------------------------------------------------------------ */
#define SCRATCH_FIRST (WM_SLOTS * (WM_MSGWORDS + 1))   /* the machine's scratch words */

static unsigned long long rng_state = 0x9E3779B97F4A7C15ULL;

static unsigned rng_next(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(rng_state >> 33);
}

static unsigned g_mem_model[WM_ADDRS];                /* committed view, resynced from wm_mem */
static int g_unknown[WM_CORES];                       /* the core ran a send/recv: its own fences are its business */
static unsigned g_sent[WM_SLOTS][WM_MSGWORDS];        /* the message currently handed to that slot */

static void resync_memory(void) {
    for (int a = 0; a < WM_ADDRS; a++) g_mem_model[a] = wm_mem(a);
}

/* the ordering guarantee, checked at the memory level: a slot that any core can
 * observe as ready must already carry the whole payload it announces */
static int check_slot_invariants(void) {
    for (int s = 0; s < WM_SLOTS; s++) {
        unsigned flag = wm_mem(WM_SLOT_FLAG(s));
        if (flag == 0) continue;
        if (flag > WM_MSGWORDS) return fail("a ready flag announces more words than a message can hold");
        for (unsigned i = 0; i < flag; i++)
            if (wm_mem(WM_SLOT_WORD(s, i)) != g_sent[s][i])
                return fail("a ready slot is observable while its payload is not (message passing was reordered)");
    }
    return 1;
}

static int test_randomized_litmus_invariants(void) {
    for (int round = 0; round < 6; round++) {
        wm_init();
        resync_memory();
        memset(g_unknown, 0, sizeof g_unknown);
        memset(g_sent, 0, sizeof g_sent);

        /* the driver's own view of each core's store buffer (only while !g_unknown) */
        static int sb_addr[WM_CORES][WM_SBUF];
        static unsigned sb_val[WM_CORES][WM_SBUF];
        int sb_n[WM_CORES];
        memset(sb_n, 0, sizeof sb_n);

        for (int op = 0; op < 400; op++) {
            int c = (int)(rng_next() % WM_CORES);
            unsigned kind = rng_next() % 8;
            /* send/recv only on a core whose buffer the driver model still tracks: a core
             * that ran a send or recv may legitimately carry its own buffered stores of a
             * mailbox word, and then the message it observes is its own view, not memory */
            if (g_unknown[c] && (kind == 5 || kind == 6)) kind = 2;

            if (kind == 0 || kind == 1) {          /* buffered store to the scratch area */
                int a = SCRATCH_FIRST + (int)(rng_next() % (WM_ADDRS - SCRATCH_FIRST));
                unsigned v = rng_next() | 1u;
                if (wm_store(c, a, v) != 0) return fail("wm_store of a valid store failed");
                if (!g_unknown[c] && sb_n[c] < WM_SBUF) {
                    sb_addr[c][sb_n[c]] = a;
                    sb_val[c][sb_n[c]] = v;
                    sb_n[c]++;
                } else if (!g_unknown[c] && sb_n[c] >= WM_SBUF - 2) {
                    if (wm_fence(c) != 0) return fail("wm_fence failed");
                    resync_memory();
                    sb_n[c] = 0;
                }
            } else if (kind == 2) {                /* fence: everything buffered becomes visible, in order */
                if (wm_fence(c) != 0) return fail("wm_fence failed");
                sb_n[c] = 0;
                g_unknown[c] = 0;
                resync_memory();
            } else if (kind == 3) {                /* the interconnect advances, one address at a time */
                int a = (int)(rng_next() % WM_ADDRS);
                int r = wm_publish(c, a);
                if (r != 0 && r != 1) return fail("wm_publish returned neither 0 nor 1");
                if (!g_unknown[c]) {
                    int hit = -1;
                    for (int i = 0; i < sb_n[c]; i++) if (sb_addr[c][i] == a) { hit = i; break; }
                    if (hit < 0) {
                        if (r != 0) return fail("wm_publish published although the core had nothing buffered for that address");
                    } else {
                        if (r != 1) return fail("wm_publish found nothing to publish for an address the core buffered");
                        for (int j = hit; j + 1 < sb_n[c]; j++) {
                            sb_addr[c][j] = sb_addr[c][j + 1];
                            sb_val[c][j] = sb_val[c][j + 1];
                        }
                        sb_n[c]--;
                    }
                }
            } else if (kind == 4) {                /* a core reads a word */
                int a = (int)(rng_next() % WM_ADDRS);
                unsigned got = wm_load(c, a);
                if (!g_unknown[c]) {
                    unsigned want = g_mem_model[a];
                    for (int i = sb_n[c] - 1; i >= 0; i--)
                        if (sb_addr[c][i] == a) { want = sb_val[c][i]; break; }
                    if (got != want) return fail("wm_load disagrees with the specified store buffer semantics");
                }
            } else if (kind == 5) {                /* a core sends a message */
                int s = (int)(rng_next() % WM_SLOTS);
                int n = 1 + (int)(rng_next() % WM_MSGWORDS);
                unsigned cand[WM_MSGWORDS];
                for (int i = 0; i < n; i++) cand[i] = rng_next() | 1u;
                int busy = (wm_load(c, WM_SLOT_FLAG(s)) != 0);
                int r = wm_send(c, s, cand, n);
                if (busy) {
                    if (r != -WM_EBUSY)
                        return fail("wm_send on a slot the sender observes as ready did not report -WM_EBUSY");
                } else if (r == -WM_EBUSY) {
                    /* acceptable: the layer may also count a message that has not been
                     * taken yet (it can still be sitting in another core's buffer) */
                } else {
                    if (r != 0) return fail("wm_send neither succeeded nor reported -WM_EBUSY on a free slot");
                    for (int i = 0; i < n; i++) g_sent[s][i] = cand[i];
                    if (wm_load(c, WM_SLOT_FLAG(s)) != (unsigned)n)
                        return fail("the sender does not observe the message it just sent");
                }
                g_unknown[c] = 1;
                sb_n[c] = 0;
            } else if (kind == 6) {               /* a core receives a message */
                int s = (int)(rng_next() % WM_SLOTS);
                unsigned out[WM_MSGWORDS];
                memset(out, 0xEE, sizeof out);
                int want = (int)wm_mem(WM_SLOT_FLAG(s));
                int r = wm_recv(c, s, out, WM_MSGWORDS);
                if (want == 0) {
                    if (r != 0) return fail("wm_recv took a message from a slot that is free in memory");
                    if (out[0] != CANARY) return fail("a free-slot receive wrote to the caller's buffer");
                } else {
                    if (r != want) return fail("wm_recv did not return the length the ready flag announces");
                    for (int i = 0; i < r; i++)
                        if (out[i] != g_sent[s][i])
                            return fail("wm_recv returned a payload the sender did not send");
                    if (wm_mem(WM_SLOT_FLAG(s)) != 0)
                        return fail("wm_recv did not free the slot for the other cores");
                }
                g_unknown[c] = 1;
                sb_n[c] = 0;
            } else {                               /* keep every buffer inside the promised capacity */
                if (wm_fence(c) != 0) return fail("wm_fence failed");
                sb_n[c] = 0;
                g_unknown[c] = 0;
                resync_memory();
            }
            resync_memory();
            if (!check_slot_invariants()) return 0;
        }
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        unsigned long long seed = (unsigned long long)strtoull(argv[1], NULL, 0);
        if (seed != 0) rng_state = seed;
    }

    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"store_buffer_and_forwarding", test_store_buffer_and_forwarding},
        {"fence_publishes_in_issue_order", test_fence_publishes_in_issue_order},
        {"mailbox_lifecycle_and_errors", test_mailbox_lifecycle_and_errors},
        {"publication_is_ordered_under_reordering", test_publication_is_ordered_under_reordering},
        {"recv_frees_the_slot_for_every_core", test_recv_frees_the_slot_for_every_core},
        {"randomized_litmus_invariants", test_randomized_litmus_invariants},
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        last_fail[0] = '\0';
        if (tests[i].fn()) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s: %s\n", tests[i].name, last_fail[0] ? last_fail : "unknown");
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
