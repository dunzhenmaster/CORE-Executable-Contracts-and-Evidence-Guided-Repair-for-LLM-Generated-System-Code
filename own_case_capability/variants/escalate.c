/* CALIBRATION VARIANT: escalate (not given to the coding agent).
 * Patched from reference/capability.c by make_variants.py.
 */
/*
 * Reference implementation of capability.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 *
 * Handles are opaque and generation-tagged (slot | generation << 8), which is what
 * makes an invalidated handle stay unusable even after its slot is reused.
 */
#include "capability.h"

#define SLOT_MASK 0xFF
#define GEN_SHIFT 8
#define GEN_MASK  0x7FFFFFULL

typedef struct {
    int used;
    unsigned long size;
    int owner;
    unsigned long long gen;
} blob_t;

typedef struct {
    int used;
    int blob;
    unsigned long long blob_gen;
    int rights;
    int parent_task;                /* the granter's coordinates; -1 for the owner */
    int parent_handle;
    unsigned long long parent_gen;
    unsigned long long gen;
} cap_t;

static int g_task_used[CAP_MAX_TASKS];
static blob_t g_blobs[CAP_MAX_BLOBS];
static cap_t g_caps[CAP_MAX_TASKS][CAP_MAX_CAPS];
static unsigned char g_data[CAP_MAX_BLOBS][CAP_BLOB_BYTES];
static unsigned long long g_gen;

static unsigned long long next_gen(void) {
    g_gen = (g_gen + 1) & GEN_MASK;
    if (g_gen == 0) g_gen = 1;
    return g_gen;
}

int cap_init(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        g_task_used[i] = 0;
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            g_caps[i][s].used = 0;
            g_caps[i][s].blob = -1;
            g_caps[i][s].blob_gen = 0;
            g_caps[i][s].rights = 0;
            g_caps[i][s].parent_task = -1;
            g_caps[i][s].parent_handle = -1;
            g_caps[i][s].parent_gen = 0;
            g_caps[i][s].gen = 0;
        }
    }
    for (int i = 0; i < CAP_MAX_BLOBS; i++) { g_blobs[i].used = 0; g_blobs[i].size = 0; g_blobs[i].owner = -1; g_blobs[i].gen = 0; }
    g_gen = 0;
    return 0;
}

int cap_task_create(void) {
    for (int i = 0; i < CAP_MAX_TASKS; i++) {
        if (g_task_used[i]) continue;
        g_task_used[i] = 1;
        return i;
    }
    return -1;
}

static cap_t *cap_lookup(int task, int handle) {
    if (task < 0 || task >= CAP_MAX_TASKS) return NULL;
    if (!g_task_used[task]) return NULL;
    if (handle < 0) return NULL;
    int slot = handle & SLOT_MASK;
    if (slot >= CAP_MAX_CAPS) return NULL;
    unsigned long long gen = ((unsigned long long)(unsigned)handle >> GEN_SHIFT) & GEN_MASK;
    cap_t *c = &g_caps[task][slot];
    if (!c->used || c->gen != gen) return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return NULL;
    if (!g_blobs[c->blob].used || g_blobs[c->blob].gen != c->blob_gen) return NULL;
    return c;
}

static int cap_install(int task, int blob, unsigned long long blob_gen, int rights,
                       int parent_task, int parent_handle, unsigned long long parent_gen) {
    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task]) return -CAP_EINVAL;
    for (int s = 0; s < CAP_MAX_CAPS; s++) {
        if (g_caps[task][s].used) continue;
        cap_t *c = &g_caps[task][s];
        c->used = 1;
        c->blob = blob;
        c->blob_gen = blob_gen;
        c->rights = rights;
        c->parent_task = parent_task;
        c->parent_handle = parent_handle;
        c->parent_gen = parent_gen;
        c->gen = next_gen();
        return s | (int)(c->gen << GEN_SHIFT);
    }
    return -CAP_ENOSPC;
}

int cap_blob_create(int task, unsigned long bytes) {
    if (task < 0 || task >= CAP_MAX_TASKS || !g_task_used[task]) return -1;
    if (bytes == 0 || bytes > CAP_BLOB_BYTES) return -1;
    int idx = -1;
    for (int i = 0; i < CAP_MAX_BLOBS; i++) if (!g_blobs[i].used) { idx = i; break; }
    if (idx < 0) return -1;
    g_blobs[idx].used = 1;
    g_blobs[idx].size = bytes;
    g_blobs[idx].owner = task;
    g_blobs[idx].gen = next_gen();
    for (unsigned long i = 0; i < bytes; i++) g_data[idx][i] = 0;
    int h = cap_install(task, idx, g_blobs[idx].gen, CAP_READ | CAP_WRITE | CAP_GRANT, -1, -1, 0);
    if (h < 0) {
        g_blobs[idx].used = 0;
        g_blobs[idx].gen = next_gen();
        return -1;
    }
    return h;
}

int cap_blob_destroy(int task, int handle) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    blob_t *b = &g_blobs[c->blob];
    if (b->owner != task) return -CAP_EPERM;
    unsigned long long bg = b->gen;
    for (int t = 0; t < CAP_MAX_TASKS; t++)
        for (int s = 0; s < CAP_MAX_CAPS; s++) {
            cap_t *e = &g_caps[t][s];
            if (e->used && e->blob == c->blob && e->blob_gen == bg) {
                e->used = 0;
                e->gen = next_gen();
            }
        }
    b->used = 0;
    b->gen = next_gen();
    return 0;
}

unsigned long cap_blob_size(int task, int handle) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return (unsigned long)-1;
    return g_blobs[c->blob].size;
}

int cap_rights(int task, int handle) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -1;
    return c->rights;
}

long cap_read(int task, int handle, unsigned long off, void *dst, unsigned long len) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_READ)) return -CAP_EPERM;
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;
    unsigned char *d = (unsigned char *)dst;
    for (unsigned long i = 0; i < len; i++) d[i] = g_data[c->blob][off + i];
    return (long)len;
}

long cap_write(int task, int handle, unsigned long off, const void *src, unsigned long len) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;
    const unsigned char *s = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++) g_data[c->blob][off + i] = s[i];
    return (long)len;
}

int cap_grant(int task, int handle, int to_task, int rights) {
    if (to_task < 0 || to_task >= CAP_MAX_TASKS || !g_task_used[to_task]) return -CAP_EINVAL;
    if (rights <= 0 || (rights & ~(CAP_READ | CAP_WRITE | CAP_GRANT)) != 0) return -CAP_EINVAL;
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    if (!(c->rights & CAP_GRANT)) return -CAP_EPERM;
    /* variant: the caller is not checked against the rights it holds */
    int h = cap_install(to_task, c->blob, c->blob_gen, rights, task, handle, c->gen);
    if (h < 0) return h;
    return h;
}

int cap_revoke(int task, int handle) {
    cap_t *c = cap_lookup(task, handle);
    if (!c) return -CAP_EINVAL;
    int root_slot = handle & SLOT_MASK;
    /* mark the derivation subtree rooted at this capability (the root survives) */
    int mt[CAP_MAX_TASKS * CAP_MAX_CAPS], mh[CAP_MAX_TASKS * CAP_MAX_CAPS];
    unsigned long long mg[CAP_MAX_TASKS * CAP_MAX_CAPS];
    int n = 0;
    mt[n] = task;
    mh[n] = root_slot;
    mg[n] = c->gen;
    n++;
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int t = 0; t < CAP_MAX_TASKS; t++)
            for (int s = 0; s < CAP_MAX_CAPS; s++) {
                cap_t *e = &g_caps[t][s];
                if (!e->used) continue;
                if (t == task && s == root_slot) continue;   /* the given capability survives */
                if (e->parent_task < 0) continue;
                for (int k = 0; k < n; k++) {
                    if (e->parent_task != mt[k]) continue;
                    if ((e->parent_handle & SLOT_MASK) != (mh[k] & SLOT_MASK)) continue;
                    if (e->parent_gen != mg[k]) continue;
                    /* mark and invalidate */
                    if (n < CAP_MAX_TASKS * CAP_MAX_CAPS) {
                        mt[n] = t;
                        mh[n] = s;
                        mg[n] = e->gen;
                        n++;
                    }
                    e->used = 0;
                    e->gen = next_gen();
                    changed = 1;
                    break;
                }
            }
    }
    return 0;
}
