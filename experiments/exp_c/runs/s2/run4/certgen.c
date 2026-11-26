/*
 * Independent reproducer for the Experiment C S2 (certificate) arm.
 *
 * This is NOT the audit and NOT the hidden suite. It is a small deterministic
 * mixed-operation driver that prints every call before making it, so a crash or
 * a corrupted/live-range violation leaves a replayable prefix. It is handed to
 * the S2 repair agents as a certificate artifact; S1 agents never see it.
 *
 * Build: gcc -std=c11 -O1 -g -I. certgen.c allocator.c -o certgen
 * Run:   ./certgen <seed>
 *
 * Exit: 0 clean; 1 invariant violation (prints CERT_FAIL); signal on crash.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "allocator.h"

#define POOL_BYTES (4u << 20)
#define MAX_LIVE 4096

static unsigned char pool[POOL_BYTES];
typedef struct { void *p; size_t n; unsigned char tag; } Live;
static Live live[MAX_LIVE];
static size_t nlive;

static unsigned state;
static unsigned rnd(void) {
    state = state * 1664525u + 1013904223u;
    return state >> 8;
}

static int die(const char *what, int op) {
    fprintf(stderr, "CERT_FAIL op=%d: %s\n", op, what);
    fflush(stderr);
    return 1;
}

static int check_overlap(int op) {
    for (size_t i = 0; i < nlive; i++)
        for (size_t j = i + 1; j < nlive; j++) {
            uintptr_t a = (uintptr_t)live[i].p, b = (uintptr_t)live[j].p;
            if (a < b + live[j].n && b < a + live[i].n)
                return die("overlapping live ranges", op);
        }
    return 0;
}

static int check_content(int op) {
    for (size_t i = 0; i < nlive; i++)
        for (size_t k = 0; k < live[i].n; k++)
            if (((unsigned char *)live[i].p)[k] != live[i].tag)
                return die("live block content corrupted", op);
    return 0;
}

static int add_live(void *p, size_t n, int op) {
    if (nlive >= MAX_LIVE) return die("driver registry overflow", op);
    live[nlive].p = p;
    live[nlive].n = n;
    live[nlive].tag = (unsigned char)(0x50 + nlive % 80);
    memset(p, live[nlive].tag, n);
    nlive++;
    return 0;
}

int main(int argc, char **argv) {
    unsigned seed = argc > 1 ? (unsigned)strtoul(argv[1], 0, 0) : 1;
    allocator_init(pool, sizeof(pool));
    nlive = 0;
    state = seed;

    for (int op = 0; op < 300; op++) {
        unsigned kind = rnd() % 5;
        if (nlive == 0) kind = 0;
        if (kind <= 1) {
            size_t n = 1 + rnd() % 512;
            if (kind == 0) {
                fprintf(stderr, "op%d malloc(%zu)\n", op, n);
                fflush(stderr);
                void *p = allocator_malloc(n);
                if (p) { if (add_live(p, n, op)) return 1; }
            } else {
                size_t a = 8u << (rnd() % 10);
                fprintf(stderr, "op%d aligned_alloc(%zu, %zu)\n", op, a, n);
                fflush(stderr);
                void *p = allocator_aligned_alloc(a, n);
                if (p) {
                    if ((uintptr_t)p % a) return die("misaligned result", op);
                    if (add_live(p, n, op)) return 1;
                }
            }
        } else if (kind == 2) {
            size_t i = rnd() % nlive;
            fprintf(stderr, "op%d free(%zu)\n", op, live[i].n);
            fflush(stderr);
            allocator_free(live[i].p);
            live[i] = live[--nlive];
        } else {
            size_t i = rnd() % nlive;
            size_t old = live[i].n, n = 1 + rnd() % 1024;
            unsigned char tag = live[i].tag;
            fprintf(stderr, "op%d realloc(%zu -> %zu)\n", op, old, n);
            fflush(stderr);
            void *p = allocator_realloc(live[i].p, n);
            if (!p) continue;
            size_t keep = old < n ? old : n;
            for (size_t k = 0; k < keep; k++)
                if (((unsigned char *)p)[k] != tag) return die("realloc lost preserved bytes", op);
            live[i].p = p;
            live[i].n = n;
            memset(p, tag, n);
        }
        if (check_overlap(op) || (op % 4 == 0 && check_content(op))) return 1;
    }
    fprintf(stderr, "CERT_CLEAN seed=%u\n", seed);
    return 0;
}
