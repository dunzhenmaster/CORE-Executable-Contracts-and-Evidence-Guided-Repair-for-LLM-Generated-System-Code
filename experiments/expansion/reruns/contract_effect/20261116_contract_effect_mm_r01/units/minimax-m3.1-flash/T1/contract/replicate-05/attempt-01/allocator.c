#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_UNIT          (sizeof(void *))
#define MAX_LIVE_BLOCKS     32768u
#define MAX_FREE_SEGMENTS   65536u
#define REALLOC_STASH_BYTES 8192u

typedef struct {
    unsigned char *ptr;
    size_t size;
} live_block_t;

typedef struct {
    size_t off;
    size_t len;
} free_seg_t;

static unsigned char *g_pool;
static size_t g_pool_bytes;

static live_block_t g_live[MAX_LIVE_BLOCKS];
static size_t g_live_count;

static free_seg_t g_free[MAX_FREE_SEGMENTS];
static size_t g_free_count;

static unsigned char g_stash[REALLOC_STASH_BYTES];

static int is_power_of_two(size_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

static int alignment_is_valid(size_t a)
{
    return is_power_of_two(a) && (a % ALIGN_UNIT) == 0;
}

static int live_lookup(void *ptr, size_t *out_index)
{
    uintptr_t target = (uintptr_t)ptr;
    size_t lo = 0;
    size_t hi = g_live_count;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if ((uintptr_t)g_live[mid].ptr < target) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    *out_index = lo;
    if (lo < g_live_count && (uintptr_t)g_live[lo].ptr == target) {
        return 1;
    }
    return 0;
}

static int live_insert(unsigned char *ptr, size_t size)
{
    size_t pos;

    if (g_live_count >= MAX_LIVE_BLOCKS) {
        return 0;
    }
    live_lookup(ptr, &pos);
    memmove(&g_live[pos + 1], &g_live[pos],
            (g_live_count - pos) * sizeof(live_block_t));
    g_live[pos].ptr = ptr;
    g_live[pos].size = size;
    g_live_count++;
    return 1;
}

static void live_remove_at(size_t pos)
{
    memmove(&g_live[pos], &g_live[pos + 1],
            (g_live_count - pos - 1) * sizeof(live_block_t));
    g_live_count--;
}

/* Free segments are kept sorted by offset and are never adjacent to each
 * other: adjacent free space is always merged into a single segment. */
static int free_insert(size_t off, size_t len)
{
    size_t pos = 0;

    if (len == 0) {
        return 1;
    }
    while (pos < g_free_count && g_free[pos].off < off) {
        pos++;
    }

    int merge_prev = (pos > 0 && g_free[pos - 1].off + g_free[pos - 1].len == off);
    int merge_next = (pos < g_free_count && off + len == g_free[pos].off);

    if (merge_prev && merge_next) {
        g_free[pos - 1].len += len + g_free[pos].len;
        memmove(&g_free[pos], &g_free[pos + 1],
                (g_free_count - pos - 1) * sizeof(free_seg_t));
        g_free_count--;
        return 1;
    }
    if (merge_prev) {
        g_free[pos - 1].len += len;
        return 1;
    }
    if (merge_next) {
        g_free[pos].off = off;
        g_free[pos].len += len;
        return 1;
    }
    if (g_free_count + 1 > MAX_FREE_SEGMENTS) {
        return 0;
    }
    memmove(&g_free[pos + 1], &g_free[pos], (g_free_count - pos) * sizeof(free_seg_t));
    g_free[pos].off = off;
    g_free[pos].len = len;
    g_free_count++;
    return 1;
}

static int free_find_fit(size_t alignment, size_t size, size_t *out_seg,
                          size_t *out_off)
{
    uintptr_t base_addr = (uintptr_t)g_pool;

    for (size_t i = 0; i < g_free_count; i++) {
        uintptr_t start = base_addr + (uintptr_t)g_free[i].off;
        uintptr_t aligned = (start + (uintptr_t)(alignment - 1)) &
                            ~(uintptr_t)(alignment - 1);
        if (aligned < start) {
            continue;
        }
        size_t cand = (size_t)(aligned - base_addr);
        size_t seg_end = g_free[i].off + g_free[i].len;
        if (cand > seg_end) {
            continue;
        }
        if (size > seg_end - cand) {
            continue;
        }
        *out_seg = i;
        *out_off = cand;
        return 1;
    }
    return 0;
}

/* Turn free segment[seg_index] into: [seg.off, alloc_off) + reserved block +
 * [alloc_off + size, seg.end). */
static int free_carve(size_t seg_index, size_t alloc_off, size_t alloc_size)
{
    size_t seg_off = g_free[seg_index].off;
    size_t seg_end = seg_off + g_free[seg_index].len;
    size_t back_off = alloc_off + alloc_size;
    free_seg_t repl[2];
    size_t n = 0;

    if (alloc_off > seg_off) {
        repl[n].off = seg_off;
        repl[n].len = alloc_off - seg_off;
        n++;
    }
    if (back_off < seg_end) {
        repl[n].off = back_off;
        repl[n].len = seg_end - back_off;
        n++;
    }
    if (g_free_count - 1 + n > MAX_FREE_SEGMENTS) {
        return 0;
    }
    memmove(&g_free[seg_index + n], &g_free[seg_index + 1],
            (g_free_count - seg_index - 1) * sizeof(free_seg_t));
    if (n > 0) {
        memcpy(&g_free[seg_index], repl, n * sizeof(free_seg_t));
    }
    g_free_count = g_free_count - 1 + n;
    return 1;
}

static void *allocate_reserved(size_t alignment, size_t size)
{
    size_t seg_index;
    size_t off;

    if (g_pool == NULL || g_pool_bytes == 0) {
        return NULL;
    }
    if (size == 0 || size > g_pool_bytes) {
        return NULL;
    }
    if (g_live_count >= MAX_LIVE_BLOCKS) {
        return NULL;
    }
    if (!free_find_fit(alignment, size, &seg_index, &off)) {
        return NULL;
    }
    if (!free_carve(seg_index, off, size)) {
        return NULL;
    }
    if (!live_insert(g_pool + off, size)) {
        return NULL;
    }
    return g_pool + off;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_live_count = 0;
    g_free_count = 0;
    if (g_pool != NULL && pool_bytes > 0) {
        g_free[0].off = 0;
        g_free[0].len = pool_bytes;
        g_free_count = 1;
    }
}

void *allocator_malloc(size_t size)
{
    return allocate_reserved(ALIGN_UNIT, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!alignment_is_valid(alignment)) {
        return NULL;
    }
    if (alignment > g_pool_bytes) {
        return NULL;
    }
    return allocate_reserved(alignment, size);
}

void allocator_free(void *ptr)
{
    size_t index;

    if (ptr == NULL || g_pool == NULL) {
        return;
    }
    if (!live_lookup(ptr, &index)) {
        return;
    }
    size_t off = (size_t)((unsigned char *)ptr - g_pool);
    size_t size = g_live[index].size;
    live_remove_at(index);
    (void)free_insert(off, size);
}

static int grow_in_place(size_t index, size_t new_size)
{
    live_block_t *blk = &g_live[index];
    size_t off = (size_t)(blk->ptr - g_pool);
    size_t need = new_size - blk->size;
    size_t want_off = off + blk->size;

    for (size_t i = 0; i < g_free_count; i++) {
        if (g_free[i].off != want_off) {
            continue;
        }
        if (g_free[i].len < need) {
            return 0;
        }
        size_t new_len = g_free[i].len - need;
        if (new_len == 0) {
            memmove(&g_free[i], &g_free[i + 1],
                    (g_free_count - i - 1) * sizeof(free_seg_t));
            g_free_count--;
        } else {
            g_free[i].off = want_off + need;
            g_free[i].len = new_len;
        }
        blk->size = new_size;
        return 1;
    }
    return 0;
}

static void shrink_in_place(size_t index, size_t new_size)
{
    live_block_t *blk = &g_live[index];
    size_t old_size = blk->size;

    if (new_size >= old_size) {
        return;
    }
    size_t off = (size_t)(blk->ptr - g_pool);
    if (free_insert(off + new_size, old_size - new_size)) {
        blk->size = new_size;
    }
}

/* Re-create a live block over the exact same pool bytes, used to undo a
 * failed realloc that temporarily released the original block. */
static int restore_block(unsigned char *ptr, size_t size)
{
    size_t off = (size_t)(ptr - g_pool);

    if (g_live_count >= MAX_LIVE_BLOCKS) {
        return 0;
    }
    for (size_t i = 0; i < g_free_count; i++) {
        size_t seg_off = g_free[i].off;
        size_t seg_end = seg_off + g_free[i].len;
        if (off < seg_off || off + size > seg_end) {
            continue;
        }
        if (!free_carve(i, off, size)) {
            return 0;
        }
        return live_insert(ptr, size);
    }
    return 0;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t index;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (g_pool == NULL) {
        return NULL;
    }
    if (!live_lookup(ptr, &index)) {
        return NULL;
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    size_t old_size = g_live[index].size;
    if (new_size <= old_size) {
        shrink_in_place(index, new_size);
        return ptr;
    }
    if (grow_in_place(index, new_size)) {
        return ptr;
    }

    void *fresh = allocator_malloc(new_size);
    if (fresh != NULL) {
        memcpy(fresh, ptr, old_size);
        allocator_free(ptr);
        return fresh;
    }

    if (old_size <= REALLOC_STASH_BYTES) {
        memcpy(g_stash, ptr, old_size);
        allocator_free(ptr);
        fresh = allocator_malloc(new_size);
        if (fresh != NULL) {
            memcpy(fresh, g_stash, old_size);
            return fresh;
        }
        (void)restore_block((unsigned char *)ptr, old_size);
    }
    return NULL;
}
