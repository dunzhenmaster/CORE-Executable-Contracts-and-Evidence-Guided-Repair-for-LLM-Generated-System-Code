/* Tiny in-memory file system. All persistent state lives in the image. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fs.h"

/* ---------------------------- image layout ---------------------------- */

#define MAGIC       0x54465331u /* "TFS1" */
#define SB_OFF      0u
#define BLKBM_OFF   8u          /* 8 bytes: 64 data blocks */
#define INBM_OFF    16u         /* 2 bytes: 16 inodes */
#define INODE_OFF   32u
#define INODE_SIZE  40u
#define INODE_BLKS  32
#define DIRENT_OFF  672u        /* 16 inodes * 6 entries * 20 bytes */
#define DIRENT_SIZE 20u
#define DIRENT_INO  16u
#define DATA_OFF    4096u       /* 64 blocks * 64 bytes */
#define NONE        0xFFu

#define IN_TYPE     0u
#define IN_OPEN     1u
#define IN_UNLINKED 2u
#define IN_SIZE     4u          /* 4-byte size */
#define IN_BLKS     8u          /* 32 block indices */

/* ------------------------------ helpers ------------------------------ */

typedef struct {
    int used;
    int ino;
    const void *img;
} handle_slot;

static handle_slot g_handles[FS_MAX_OPEN];

static unsigned char rd8(const void *image, size_t off)
{
    return ((const unsigned char *)image)[off];
}

static void wr8(void *image, size_t off, unsigned val)
{
    ((unsigned char *)image)[off] = (unsigned char)val;
}

static uint32_t rd32(const void *image, size_t off)
{
    uint32_t v;
    memcpy(&v, (const unsigned char *)image + off, sizeof v);
    return v;
}

static void wr32(void *image, size_t off, uint32_t val)
{
    memcpy((unsigned char *)image + off, &val, sizeof val);
}

static int img_ok(const void *image)
{
    return image != NULL && rd32(image, SB_OFF) == MAGIC;
}

static int bm_test(const void *image, size_t off, int idx)
{
    return (rd8(image, off + (size_t)(idx / 8)) >> (idx % 8)) & 1;
}

static void bm_set(void *image, size_t off, int idx)
{
    size_t o = off + (size_t)(idx / 8);
    wr8(image, o, rd8(image, o) | (unsigned)(1u << (idx % 8)));
}

static void bm_clear(void *image, size_t off, int idx)
{
    size_t o = off + (size_t)(idx / 8);
    wr8(image, o, rd8(image, o) & ~(unsigned)(1u << (idx % 8)));
}

/* ------------------------------- inodes ------------------------------- */

static size_t inode_off(int ino)
{
    return INODE_OFF + (size_t)ino * INODE_SIZE;
}

static int inode_type(const void *image, int ino)
{
    return (int)rd8(image, inode_off(ino) + IN_TYPE);
}

static unsigned inode_open(const void *image, int ino)
{
    return rd8(image, inode_off(ino) + IN_OPEN);
}

static uint32_t inode_size(const void *image, int ino)
{
    return rd32(image, inode_off(ino) + IN_SIZE);
}

static void inode_set_size(void *image, int ino, uint32_t size)
{
    wr32(image, inode_off(ino) + IN_SIZE, size);
}

static int inode_block(const void *image, int ino, int bi)
{
    return (int)rd8(image, inode_off(ino) + IN_BLKS + (size_t)bi);
}

static void inode_set_block(void *image, int ino, int bi, int blk)
{
    wr8(image, inode_off(ino) + IN_BLKS + (size_t)bi, (unsigned)blk);
}

static void block_free(void *image, int blk)
{
    bm_clear(image, BLKBM_OFF, blk);
}

static int block_alloc(void *image)
{
    for (int b = 0; b < FS_MAX_BLOCKS; b++) {
        if (bm_test(image, BLKBM_OFF, b)) continue;
        bm_set(image, BLKBM_OFF, b);
        memset((unsigned char *)image + DATA_OFF + (size_t)b * FS_BLOCK_SIZE,
               0, FS_BLOCK_SIZE);
        return b;
    }
    return -1;
}

static int inode_alloc(void *image, int type)
{
    for (int i = 0; i < FS_MAX_INODES; i++) {
        if (bm_test(image, INBM_OFF, i)) continue;
        bm_set(image, INBM_OFF, i);
        size_t o = inode_off(i);
        memset((unsigned char *)image + o, 0, INODE_SIZE);
        wr8(image, o + IN_TYPE, (unsigned)type);
        memset((unsigned char *)image + o + IN_BLKS, NONE, INODE_BLKS);
        return i;
    }
    return -1;
}

static void inode_release(void *image, int ino)
{
    int nblk = (int)((inode_size(image, ino) + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
    if (nblk > INODE_BLKS) nblk = INODE_BLKS;
    for (int b = 0; b < nblk; b++) {
        int blk = inode_block(image, ino, b);
        if (blk >= 0 && blk < FS_MAX_BLOCKS) block_free(image, blk);
    }
    size_t o = inode_off(ino);
    memset((unsigned char *)image + o, 0, INODE_SIZE);
    memset((unsigned char *)image + o + IN_BLKS, NONE, INODE_BLKS);
    bm_clear(image, INBM_OFF, ino);
}

static int blocks_for(size_t bytes)
{
    return (int)((bytes + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

static int count_free_blocks(const void *image)
{
    int n = 0;
    for (int b = 0; b < FS_MAX_BLOCKS; b++)
        if (!bm_test(image, BLKBM_OFF, b)) n++;
    return n;
}

/* ---------------------------- directories ----------------------------- */

static size_t dirent_off(int dino, int slot)
{
    return DIRENT_OFF + ((size_t)dino * FS_MAX_DIRENTS + (size_t)slot) * DIRENT_SIZE;
}

static int dir_find(const void *image, int dino, const char *name)
{
    for (int s = 0; s < FS_MAX_DIRENTS; s++) {
        size_t o = dirent_off(dino, s);
        if (rd8(image, o + DIRENT_INO) == NONE) continue;
        if (strcmp((const char *)image + o, name) == 0) return s;
    }
    return -1;
}

static int dir_count(const void *image, int dino)
{
    int n = 0;
    for (int s = 0; s < FS_MAX_DIRENTS; s++)
        if (rd8(image, dirent_off(dino, s) + DIRENT_INO) != NONE) n++;
    return n;
}

static int dir_free_slot(const void *image, int dino)
{
    for (int s = 0; s < FS_MAX_DIRENTS; s++)
        if (rd8(image, dirent_off(dino, s) + DIRENT_INO) == NONE) return s;
    return -1;
}

static void dir_link(void *image, int dino, int slot, const char *name, int ino)
{
    size_t o = dirent_off(dino, slot);
    size_t len = strlen(name);
    memset((unsigned char *)image + o, 0, DIRENT_SIZE);
    memcpy((unsigned char *)image + o, name, len);
    wr8(image, o + DIRENT_INO, (unsigned)ino);
}

static void dir_unlink(void *image, int dino, int slot)
{
    size_t o = dirent_off(dino, slot);
    memset((unsigned char *)image + o, 0, DIRENT_SIZE);
    wr8(image, o + DIRENT_INO, NONE);
}

/* ------------------------------ paths --------------------------------- */

typedef struct {
    int n;
    char name[FS_MAX_DEPTH][FS_MAX_NAME + 1];
} path_t;

static int path_parse(const char *path, path_t *p)
{
    if (path == NULL) return -FS_EINVAL;
    if (path[0] != '/') return -FS_EINVAL;
    if (strlen(path) > FS_MAX_PATH) return -FS_EINVAL;

    p->n = 0;
    size_t i = 1;
    if (path[i] == '\0') return 0;

    for (;;) {
        size_t len = 0;
        if (p->n >= FS_MAX_DEPTH) return -FS_EINVAL;
        while (path[i] != '\0' && path[i] != '/') {
            unsigned char c = (unsigned char)path[i];
            int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok) return -FS_EINVAL;
            if (len >= FS_MAX_NAME) return -FS_EINVAL;
            p->name[p->n][len++] = (char)c;
            i++;
        }
        if (len == 0) return -FS_EINVAL;
        p->name[p->n][len] = '\0';
        p->n++;
        if (path[i] == '\0') break;
        i++; /* skip '/' */
        if (path[i] == '\0') return -FS_EINVAL; /* trailing slash */
    }
    /* The root counts as one component. */
    if (p->n + 1 > FS_MAX_DEPTH) return -FS_EINVAL;
    return 0;
}

/* Resolve all components but the last; the result must be a directory. */
static int resolve_parent(const void *image, const path_t *p, int *parent)
{
    int cur = 0;
    for (int i = 0; i + 1 < p->n; i++) {
        if (inode_type(image, cur) != FS_DIR) return -FS_ENOTDIR;
        int s = dir_find(image, cur, p->name[i]);
        if (s < 0) return -FS_ENOENT;
        cur = (int)rd8(image, dirent_off(cur, s) + DIRENT_INO);
    }
    if (inode_type(image, cur) != FS_DIR) return -FS_ENOTDIR;
    *parent = cur;
    return 0;
}

static int resolve_full(const void *image, const path_t *p, int *out)
{
    int cur = 0;
    for (int i = 0; i < p->n; i++) {
        if (inode_type(image, cur) != FS_DIR) return -FS_ENOTDIR;
        int s = dir_find(image, cur, p->name[i]);
        if (s < 0) return -FS_ENOENT;
        cur = (int)rd8(image, dirent_off(cur, s) + DIRENT_INO);
    }
    *out = cur;
    return 0;
}

/* ---------------------------- byte access ----------------------------- */

static void read_range(const void *image, int ino, size_t off, void *dst, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    while (n > 0) {
        int bi = (int)(off / FS_BLOCK_SIZE);
        size_t bo = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        if (chunk > n) chunk = n;
        int blk = inode_block(image, ino, bi);
        if (blk >= 0 && blk < FS_MAX_BLOCKS) {
            memcpy(d, (const unsigned char *)image + DATA_OFF +
                      (size_t)blk * FS_BLOCK_SIZE + bo, chunk);
        } else {
            memset(d, 0, chunk);
        }
        d += chunk;
        off += chunk;
        n -= chunk;
    }
}

/* src == NULL writes zeros. Blocks covering the range must be allocated. */
static void write_range(void *image, int ino, size_t off,
                        const unsigned char *src, size_t n)
{
    while (n > 0) {
        int bi = (int)(off / FS_BLOCK_SIZE);
        size_t bo = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        if (chunk > n) chunk = n;
        int blk = inode_block(image, ino, bi);
        if (blk >= 0 && blk < FS_MAX_BLOCKS) {
            unsigned char *p = (unsigned char *)image + DATA_OFF +
                               (size_t)blk * FS_BLOCK_SIZE + bo;
            if (src != NULL) memcpy(p, src, chunk);
            else memset(p, 0, chunk);
        }
        if (src != NULL) src += chunk;
        off += chunk;
        n -= chunk;
    }
}

/* Grow an inode so that it covers new_size bytes, zero-filling the gap.
 * Returns 0 or a negative error; performs no change on failure. */
static int grow_inode(void *image, int ino, size_t old_size, size_t new_size)
{
    int have = blocks_for(old_size);
    int need = blocks_for(new_size);
    int delta = need - have;
    size_t bi;

    if (delta > 0) {
        if (count_free_blocks(image) < delta) return -FS_ENOSPC;
        for (bi = (size_t)have; bi < (size_t)need; bi++) {
            int blk = block_alloc(image);
            if (blk < 0) {
                for (size_t rb = (size_t)have; rb < bi; rb++) {
                    block_free(image, inode_block(image, ino, (int)rb));
                    inode_set_block(image, ino, (int)rb, NONE);
                }
                return -FS_ENOSPC;
            }
            inode_set_block(image, ino, (int)bi, blk);
        }
    }
    if (new_size > old_size)
        write_range(image, ino, old_size, NULL, new_size - old_size);
    return 0;
}

/* ------------------------------- handles ------------------------------ */

static handle_slot *get_handle(void *image, int fd)
{
    if (image == NULL || fd < 0 || fd >= FS_MAX_OPEN) return NULL;
    handle_slot *h = &g_handles[fd];
    if (!h->used || h->img != image) return NULL;
    return h;
}

static int any_handle_open(void)
{
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (g_handles[i].used) return 1;
    return 0;
}

/* ------------------------------- public ------------------------------- */

size_t fs_image_size(void)
{
    return (size_t)FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    if (image == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;

    memset(image, 0, FS_IMAGE_SIZE);
    wr32(image, SB_OFF, MAGIC);

    for (int d = 0; d < FS_MAX_INODES; d++)
        for (int s = 0; s < FS_MAX_DIRENTS; s++)
            wr8(image, dirent_off(d, s) + DIRENT_INO, NONE);

    if (inode_alloc(image, FS_DIR) != 0) return -FS_ENOSPC;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (image == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;
    if (rd32(image, SB_OFF) != MAGIC) return -FS_EINVAL;
    if (inode_type(image, 0) != FS_DIR) return -FS_EINVAL;
    return 0;
}

int fs_unmount(void *image)
{
    if (image == NULL) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;
    return 0;
}

static int make_node(void *image, const char *path, int type)
{
    path_t p;
    int parent, slot, ino, rc;

    if (!img_ok(image)) return -FS_EINVAL;
    rc = path_parse(path, &p);
    if (rc < 0) return rc;
    if (p.n == 0) return -FS_EEXIST; /* root already exists */

    rc = resolve_parent(image, &p, &parent);
    if (rc < 0) return rc;
    if (dir_find(image, parent, p.name[p.n - 1]) >= 0) return -FS_EEXIST;
    if (dir_count(image, parent) >= FS_MAX_DIRENTS) return -FS_ENOSPC;
    slot = dir_free_slot(image, parent);
    if (slot < 0) return -FS_ENOSPC;

    ino = inode_alloc(image, type);
    if (ino < 0) return -FS_ENOSPC;

    dir_link(image, parent, slot, p.name[p.n - 1], ino);
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return make_node(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return make_node(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    path_t p;
    int parent, slot, ino, rc;

    if (!img_ok(image)) return -FS_EINVAL;
    rc = path_parse(path, &p);
    if (rc < 0) return rc;
    if (p.n == 0) return -FS_EISDIR;

    rc = resolve_parent(image, &p, &parent);
    if (rc < 0) return rc;
    slot = dir_find(image, parent, p.name[p.n - 1]);
    if (slot < 0) return -FS_ENOENT;

    ino = (int)rd8(image, dirent_off(parent, slot) + DIRENT_INO);
    if (inode_type(image, ino) == FS_DIR) return -FS_EISDIR;

    dir_unlink(image, parent, slot);
    if (inode_open(image, ino) == 0) {
        inode_release(image, ino);
    } else {
        wr8(image, inode_off(ino) + IN_UNLINKED, 1);
    }
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    path_t p;
    int parent, slot, ino, rc;

    if (!img_ok(image)) return -FS_EINVAL;
    rc = path_parse(path, &p);
    if (rc < 0) return rc;
    if (p.n == 0) return -FS_EINVAL; /* cannot remove the root */

    rc = resolve_parent(image, &p, &parent);
    if (rc < 0) return rc;
    slot = dir_find(image, parent, p.name[p.n - 1]);
    if (slot < 0) return -FS_ENOENT;

    ino = (int)rd8(image, dirent_off(parent, slot) + DIRENT_INO);
    if (inode_type(image, ino) != FS_DIR) return -FS_ENOTDIR;
    if (dir_count(image, ino) != 0) return -FS_ENOTEMPTY;

    dir_unlink(image, parent, slot);
    inode_release(image, ino);
    return 0;
}

int fs_open(void *image, const char *path)
{
    path_t p;
    int ino, fd, rc;
    unsigned oc;

    if (!img_ok(image)) return -FS_EINVAL;
    rc = path_parse(path, &p);
    if (rc < 0) return rc;
    if (p.n == 0) return -FS_EISDIR;

    rc = resolve_full(image, &p, &ino);
    if (rc < 0) return rc;
    if (inode_type(image, ino) != FS_FILE) return -FS_EISDIR;

    fd = -1;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (!g_handles[i].used) {
            fd = i;
            break;
        }
    }
    if (fd < 0) return -FS_EMFILE;

    oc = inode_open(image, ino);
    if (oc >= 255u) return -FS_EMFILE;
    wr8(image, inode_off(ino) + IN_OPEN, oc + 1u);
    g_handles[fd].used = 1;
    g_handles[fd].ino = ino;
    g_handles[fd].img = image;
    return fd;
}

int fs_close(void *image, int fd)
{
    handle_slot *h = get_handle(image, fd);
    if (h == NULL) return -FS_EBADF;

    int ino = h->ino;
    h->used = 0;
    h->ino = 0;
    h->img = NULL;

    unsigned oc = inode_open(image, ino);
    if (oc > 0) oc--;
    wr8(image, inode_off(ino) + IN_OPEN, oc);
    if (oc == 0 && rd8(image, inode_off(ino) + IN_UNLINKED) != 0)
        inode_release(image, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    handle_slot *h = get_handle(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (len == 0) return 0;

    int ino = h->ino;
    size_t size = (size_t)inode_size(image, ino);
    if (off >= size) return 0;

    size_t count = size - off;
    if (count > len) count = len;
    if (buf == NULL) return -FS_EINVAL;

    read_range(image, ino, off, buf, count);
    return (long)count;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    handle_slot *h = get_handle(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (off > (size_t)FS_MAX_FILE_BYTES ||
        len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    int ino = h->ino;
    size_t old_size = (size_t)inode_size(image, ino);
    size_t end = off + len;
    size_t new_size = end > old_size ? end : old_size;
    int rc;

    rc = grow_inode(image, ino, old_size, new_size);
    if (rc < 0) return rc;

    if (off > old_size)
        write_range(image, ino, old_size, NULL, off - old_size);
    write_range(image, ino, off, (const unsigned char *)buf, len);
    inode_set_size(image, ino, (uint32_t)new_size);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    handle_slot *h = get_handle(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;

    int ino = h->ino;
    size_t old_size = (size_t)inode_size(image, ino);
    if (size == old_size) return 0;

    if (size > old_size) {
        int rc = grow_inode(image, ino, old_size, size);
        if (rc < 0) return rc;
    } else {
        int keep = blocks_for(size);
        int have = blocks_for(old_size);
        for (int bi = keep; bi < have; bi++) {
            int blk = inode_block(image, ino, bi);
            if (blk >= 0 && blk < FS_MAX_BLOCKS) block_free(image, blk);
            inode_set_block(image, ino, bi, NONE);
        }
    }
    inode_set_size(image, ino, (uint32_t)size);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    path_t p;
    int ino, rc;

    if (!img_ok(image)) return -FS_EINVAL;
    if (st == NULL) return -FS_EINVAL;
    rc = path_parse(path, &p);
    if (rc < 0) return rc;
    rc = resolve_full(image, &p, &ino);
    if (rc < 0) return rc;

    st->type = inode_type(image, ino);
    st->size = st->type == FS_DIR ? 0 : (size_t)inode_size(image, ino);
    return 0;
}

int fs_free_blocks(void *image)
{
    if (!img_ok(image)) return -FS_EINVAL;
    return count_free_blocks(image);
}
