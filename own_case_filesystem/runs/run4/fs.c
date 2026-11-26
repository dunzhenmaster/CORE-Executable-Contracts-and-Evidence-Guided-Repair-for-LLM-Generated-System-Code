#include "fs.h"

#include <stdint.h>
#include <string.h>

/*
 * Image layout (all offsets in bytes, FS_IMAGE_SIZE == 8192):
 *
 *   0    .. 64     superblock: magic (u32), mounted flag (u32)
 *   64   .. 704    inode table: 16 inodes * 40 bytes
 *   704  .. 712    data-block bitmap: 64 bits
 *   712  .. 2632   directory entries: 16 inodes * 6 entries * 20 bytes
 *   4096 .. 8192   data blocks: 64 blocks * 64 bytes
 *
 * Inode (40 bytes):
 *   0 type (0 free, FS_FILE, FS_DIR), 1 flags (bit0 orphan),
 *   2 open-count, 3 reserved, 4 size (u16), 6..37 block pointers,
 *   38..39 reserved.
 *
 * Directory entry (20 bytes): name[16] (NUL-padded), inode (1 byte),
 * 0xFF inode means an empty slot.
 */

#define FS_MAGIC 0x53463121u

#define SB_MAGIC_OFF   0u
#define SB_MOUNTED_OFF 4u

#define INODE_BASE 64u
#define INODE_SIZE 40u

#define IN_TYPE   0u
#define IN_FLAGS  1u
#define IN_OPEN   2u
#define IN_SIZE   4u
#define IN_BLOCKS 6u

#define BLOCK_NONE 0xFFu

#define BMAP_BASE  704u
#define BMAP_BYTES 8u

#define DIRENT_BASE    (BMAP_BASE + BMAP_BYTES)
#define DIRENT_SIZE    20u
#define DIRENT_INO_OFF 16u
#define DIRENT_EMPTY   0xFFu
#define DIRENT_COUNT   (FS_MAX_INODES * FS_MAX_DIRENTS)

#define DATA_BASE 4096u
#define DATA_END  (DATA_BASE + (FS_BLOCK_SIZE * FS_MAX_BLOCKS))

_Static_assert(INODE_BASE + INODE_SIZE * FS_MAX_INODES == BMAP_BASE,
               "inode table layout");
_Static_assert(DIRENT_BASE + DIRENT_SIZE * DIRENT_COUNT <= DATA_BASE,
               "directory entry layout");
_Static_assert(DATA_END == FS_IMAGE_SIZE, "data block layout");

typedef struct {
    int used;
    void *image;
    int inode;
} fs_handle;

static fs_handle g_handles[FS_MAX_OPEN];

/* ------------------------------------------------------------------ */
/* Small byte-order-neutral scalar accessors                           */
/* ------------------------------------------------------------------ */

static uint16_t rd16(const unsigned char *p)
{
    uint16_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void wr16(unsigned char *p, uint16_t v)
{
    memcpy(p, &v, sizeof v);
}

static void wr32(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, sizeof v);
}

/* ------------------------------------------------------------------ */
/* Inode access                                                        */
/* ------------------------------------------------------------------ */

static unsigned char *ino_at(unsigned char *img, int idx)
{
    return img + INODE_BASE + (size_t)idx * INODE_SIZE;
}

static int ino_type(unsigned char *img, int idx)
{
    return (int)ino_at(img, idx)[IN_TYPE];
}

static size_t ino_size(unsigned char *img, int idx)
{
    return (size_t)rd16(ino_at(img, idx) + IN_SIZE);
}

static void ino_set_size(unsigned char *img, int idx, size_t size)
{
    wr16(ino_at(img, idx) + IN_SIZE, (uint16_t)size);
}

static int ino_open_count(unsigned char *img, int idx)
{
    return (int)ino_at(img, idx)[IN_OPEN];
}

static void ino_set_open(unsigned char *img, int idx, int count)
{
    ino_at(img, idx)[IN_OPEN] = (unsigned char)count;
}

static int ino_is_orphan(unsigned char *img, int idx)
{
    return (ino_at(img, idx)[IN_FLAGS] & 1u) != 0;
}

static void ino_set_orphan(unsigned char *img, int idx)
{
    ino_at(img, idx)[IN_FLAGS] |= 1u;
}

static int ino_block(unsigned char *img, int idx, int slot)
{
    unsigned char v = ino_at(img, idx)[IN_BLOCKS + slot];
    return v == BLOCK_NONE ? -1 : (int)v;
}

static void ino_set_block(unsigned char *img, int idx, int slot, int block)
{
    ino_at(img, idx)[IN_BLOCKS + slot] =
        (block < 0) ? (unsigned char)BLOCK_NONE : (unsigned char)block;
}

static int ino_block_count(unsigned char *img, int idx)
{
    int count = 0;
    int slot;
    for (slot = 0; slot < FS_MAX_FILE_BLOCKS; slot++) {
        if (ino_block(img, idx, slot) >= 0)
            count++;
    }
    return count;
}

static void bmap_set(unsigned char *img, int b, int used);

static int ino_find_free(unsigned char *img)
{
    int i;
    for (i = 0; i < FS_MAX_INODES; i++) {
        if (ino_type(img, i) == 0)
            return i;
    }
    return -1;
}

static int ino_alloc(unsigned char *img, int type)
{
    int idx = ino_find_free(img);
    unsigned char *p;
    if (idx < 0)
        return -1;
    p = ino_at(img, idx);
    memset(p, 0, INODE_SIZE);
    memset(p + IN_BLOCKS, BLOCK_NONE, FS_MAX_FILE_BLOCKS);
    p[IN_TYPE] = (unsigned char)type;
    return idx;
}

/* Free an inode and every data block it references. */
static void ino_release(unsigned char *img, int idx)
{
    unsigned char *p = ino_at(img, idx);
    int slot;
    for (slot = 0; slot < FS_MAX_FILE_BLOCKS; slot++) {
        int b = ino_block(img, idx, slot);
        if (b >= 0 && b < FS_MAX_BLOCKS)
            bmap_set(img, b, 0);
        p[IN_BLOCKS + slot] = BLOCK_NONE;
    }
    p[IN_TYPE] = 0;
    p[IN_FLAGS] = 0;
    p[IN_OPEN] = 0;
    wr16(p + IN_SIZE, 0);
}

/* ------------------------------------------------------------------ */
/* Data block bitmap                                                   */
/* ------------------------------------------------------------------ */

static int bmap_used(unsigned char *img, int b)
{
    return (int)((img[BMAP_BASE + (size_t)(b / 8)] >> (b % 8)) & 1u);
}

static void bmap_set(unsigned char *img, int b, int used)
{
    unsigned char *p = img + BMAP_BASE + (size_t)(b / 8);
    unsigned char mask = (unsigned char)(1u << (b % 8));
    if (used)
        *p |= mask;
    else
        *p &= (unsigned char)~mask;
}

static int bmap_free_count(unsigned char *img)
{
    int b;
    int count = 0;
    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!bmap_used(img, b))
            count++;
    }
    return count;
}

static int bmap_alloc(unsigned char *img)
{
    int b;
    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!bmap_used(img, b)) {
            bmap_set(img, b, 1);
            return b;
        }
    }
    return -1;
}

static unsigned char *block_at(unsigned char *img, int b)
{
    return img + DATA_BASE + (size_t)b * FS_BLOCK_SIZE;
}

/* Append `count` zeroed blocks to the inode's packed block list. */
static int ino_add_blocks(unsigned char *img, int idx, int count)
{
    int slot = 0;
    int done = 0;

    while (slot < FS_MAX_FILE_BLOCKS && ino_block(img, idx, slot) >= 0)
        slot++;
    while (done < count) {
        int b;
        if (slot >= FS_MAX_FILE_BLOCKS)
            return -1;
        b = bmap_alloc(img);
        if (b < 0)
            return -1;
        ino_set_block(img, idx, slot, b);
        memset(block_at(img, b), 0, FS_BLOCK_SIZE);
        slot++;
        done++;
    }
    return 0;
}

/* Zero the file byte range [begin, end) (all covered blocks exist). */
static void ino_zero_range(unsigned char *img, int idx, size_t begin, size_t end)
{
    size_t pos = begin;
    while (pos < end) {
        size_t block = pos / FS_BLOCK_SIZE;
        size_t within = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - within;
        int b;
        if (chunk > end - pos)
            chunk = end - pos;
        b = (block < FS_MAX_FILE_BLOCKS) ? ino_block(img, idx, (int)block) : -1;
        if (b >= 0)
            memset(block_at(img, b) + within, 0, chunk);
        pos += chunk;
    }
}

static void ino_write_bytes(unsigned char *img, int idx, size_t off,
                            const unsigned char *src, size_t len)
{
    size_t done = 0;
    while (done < len) {
        size_t pos = off + done;
        size_t block = pos / FS_BLOCK_SIZE;
        size_t within = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - within;
        int b;
        if (chunk > len - done)
            chunk = len - done;
        b = (block < FS_MAX_FILE_BLOCKS) ? ino_block(img, idx, (int)block) : -1;
        if (b >= 0)
            memcpy(block_at(img, b) + within, src + done, chunk);
        done += chunk;
    }
}

static void ino_read_bytes(unsigned char *img, int idx, size_t off,
                           unsigned char *dst, size_t len)
{
    size_t done = 0;
    while (done < len) {
        size_t pos = off + done;
        size_t block = pos / FS_BLOCK_SIZE;
        size_t within = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - within;
        int b;
        if (chunk > len - done)
            chunk = len - done;
        b = (block < FS_MAX_FILE_BLOCKS) ? ino_block(img, idx, (int)block) : -1;
        if (b >= 0)
            memcpy(dst + done, block_at(img, b) + within, chunk);
        else
            memset(dst + done, 0, chunk);
        done += chunk;
    }
}

/* ------------------------------------------------------------------ */
/* Directory entries                                                   */
/* ------------------------------------------------------------------ */

static unsigned char *dirent_at(unsigned char *img, int dir, int slot)
{
    return img + DIRENT_BASE +
           ((size_t)dir * FS_MAX_DIRENTS + (size_t)slot) * DIRENT_SIZE;
}

static int dirent_ino(unsigned char *img, int dir, int slot)
{
    return (int)dirent_at(img, dir, slot)[DIRENT_INO_OFF];
}

static int dirent_slot(unsigned char *img, int dir, const char *name)
{
    int s;
    for (s = 0; s < FS_MAX_DIRENTS; s++) {
        unsigned char *d = dirent_at(img, dir, s);
        if (d[DIRENT_INO_OFF] == DIRENT_EMPTY)
            continue;
        if (strcmp((const char *)d, name) == 0)
            return s;
    }
    return -1;
}

static int dirent_free_slot(unsigned char *img, int dir)
{
    int s;
    for (s = 0; s < FS_MAX_DIRENTS; s++) {
        if (dirent_at(img, dir, s)[DIRENT_INO_OFF] == DIRENT_EMPTY)
            return s;
    }
    return -1;
}

static int dirent_add(unsigned char *img, int dir, const char *name, int ino)
{
    int slot = dirent_free_slot(img, dir);
    unsigned char *d;
    size_t len;
    if (slot < 0)
        return -1;
    d = dirent_at(img, dir, slot);
    len = strlen(name);
    memset(d, 0, DIRENT_SIZE);
    memcpy(d, name, len);
    d[DIRENT_INO_OFF] = (unsigned char)ino;
    return 0;
}

static void dirent_remove(unsigned char *img, int dir, int slot)
{
    unsigned char *d = dirent_at(img, dir, slot);
    memset(d, 0, DIRENT_SIZE);
    d[DIRENT_INO_OFF] = DIRENT_EMPTY;
}

static int dir_is_empty(unsigned char *img, int dir)
{
    int s;
    for (s = 0; s < FS_MAX_DIRENTS; s++) {
        if (dirent_ino(img, dir, s) != (int)DIRENT_EMPTY)
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

static int name_char_ok(unsigned char c)
{
    if (c >= 'a' && c <= 'z')
        return 1;
    if (c >= 'A' && c <= 'Z')
        return 1;
    if (c >= '0' && c <= '9')
        return 1;
    return c == '_' || c == '-';
}

/*
 * Validate an absolute path and split it into components.  On success
 * *ncomp is 0 for "/" and 1..FS_MAX_DEPTH-1 otherwise.
 */
static int parse_path(const char *path,
                      char names[FS_MAX_DEPTH][FS_MAX_NAME + 1],
                      int *ncomp)
{
    size_t len = 0;
    size_t i;
    int n = 0;

    if (path == NULL)
        return -FS_EINVAL;
    while (len <= (size_t)FS_MAX_PATH && path[len] != '\0')
        len++;
    if (len > (size_t)FS_MAX_PATH)
        return -FS_EINVAL;
    if (len == 0 || path[0] != '/')
        return -FS_EINVAL;
    if (len == 1) {
        *ncomp = 0;
        return 0;
    }

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t clen;
        size_t k;
        while (i < len && path[i] != '/')
            i++;
        clen = i - start;
        if (clen == 0 || clen > (size_t)FS_MAX_NAME)
            return -FS_EINVAL;
        for (k = 0; k < clen; k++) {
            if (!name_char_ok((unsigned char)path[start + k]))
                return -FS_EINVAL;
        }
        if (n >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL;
        memcpy(names[n], path + start, clen);
        names[n][clen] = '\0';
        n++;
        if (i < len) {
            i++; /* skip the separator */
            if (i == len)
                return -FS_EINVAL; /* trailing slash */
        }
    }
    *ncomp = n;
    return 0;
}

/*
 * Resolve the parent directory of names[0..n-1] (n >= 1).  *parent is the
 * parent inode and *final_ino is the final component's inode, or -1 if the
 * final name does not exist.
 */
static int walk_parent(unsigned char *img,
                       const char names[FS_MAX_DEPTH][FS_MAX_NAME + 1],
                       int n, int *parent, int *final_ino)
{
    int cur = 0;
    int i;
    int slot;

    for (i = 0; i + 1 < n; i++) {
        int idx;
        slot = dirent_slot(img, cur, names[i]);
        if (slot < 0)
            return -FS_ENOENT;
        idx = dirent_ino(img, cur, slot);
        if (idx >= FS_MAX_INODES || ino_type(img, idx) == 0)
            return -FS_ENOENT;
        if (ino_type(img, idx) != FS_DIR)
            return -FS_ENOTDIR;
        cur = idx;
    }

    slot = dirent_slot(img, cur, names[n - 1]);
    *parent = cur;
    if (slot < 0) {
        *final_ino = -1;
    } else {
        int idx = dirent_ino(img, cur, slot);
        *final_ino = (idx >= 0 && idx < FS_MAX_INODES) ? idx : -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Handles and image validation                                        */
/* ------------------------------------------------------------------ */

static int image_has_open(const void *image)
{
    int i;
    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (g_handles[i].used &&
            (const void *)g_handles[i].image == image)
            return 1;
    }
    return 0;
}

static int img_valid(const void *image)
{
    if (image == NULL)
        return 0;
    return rd32((const unsigned char *)image + SB_MAGIC_OFF) == FS_MAGIC;
}

static int handle_inode(void *image, int fd)
{
    fs_handle *h;
    unsigned char *img;
    if (fd < 0 || fd >= FS_MAX_OPEN)
        return -1;
    h = &g_handles[fd];
    if (!h->used || h->image != image)
        return -1;
    img = (unsigned char *)image;
    if (h->inode < 0 || h->inode >= FS_MAX_INODES)
        return -1;
    if (ino_type(img, h->inode) == 0)
        return -1;
    return h->inode;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    unsigned char *img = (unsigned char *)image;
    int i;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (image_has_open(image))
        return -FS_EBUSY;

    memset(img, 0, FS_IMAGE_SIZE);
    wr32(img + SB_MAGIC_OFF, FS_MAGIC);
    wr32(img + SB_MOUNTED_OFF, 0);

    for (i = 0; i < FS_MAX_INODES; i++) {
        unsigned char *p = ino_at(img, i);
        memset(p, 0, INODE_SIZE);
        memset(p + IN_BLOCKS, BLOCK_NONE, FS_MAX_FILE_BLOCKS);
    }
    ino_at(img, 0)[IN_TYPE] = FS_DIR;

    for (i = 0; i < DIRENT_COUNT; i++)
        img[DIRENT_BASE + (size_t)i * DIRENT_SIZE + DIRENT_INO_OFF] =
            DIRENT_EMPTY;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    unsigned char *img = (unsigned char *)image;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (rd32(img + SB_MAGIC_OFF) != FS_MAGIC)
        return -FS_EINVAL;
    if (ino_type(img, 0) != FS_DIR)
        return -FS_EINVAL;
    if (image_has_open(image))
        return -FS_EBUSY;
    wr32(img + SB_MOUNTED_OFF, 1);
    return 0;
}

int fs_unmount(void *image)
{
    unsigned char *img = (unsigned char *)image;

    if (image == NULL || !img_valid(image))
        return -FS_EINVAL;
    if (image_has_open(image))
        return -FS_EBUSY;
    wr32(img + SB_MOUNTED_OFF, 0);
    return 0;
}

static int make_entry(void *image, const char *path, int type)
{
    unsigned char *img = (unsigned char *)image;
    char names[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int parent = 0;
    int final_ino = -1;
    int r;

    if (!img_valid(image))
        return -FS_EINVAL;
    r = parse_path(path, names, &n);
    if (r != 0)
        return r;
    if (n == 0)
        return -FS_EEXIST;
    r = walk_parent(img, names, n, &parent, &final_ino);
    if (r != 0)
        return r;
    if (final_ino >= 0)
        return -FS_EEXIST;
    if (dirent_free_slot(img, parent) < 0)
        return -FS_ENOSPC;
    if (ino_find_free(img) < 0)
        return -FS_ENOSPC;

    {
        int idx = ino_alloc(img, type);
        if (idx < 0)
            return -FS_ENOSPC;
        if (dirent_add(img, parent, names[n - 1], idx) != 0) {
            ino_release(img, idx);
            return -FS_ENOSPC;
        }
    }
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return make_entry(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return make_entry(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    char names[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int parent = 0;
    int final_ino = -1;
    int slot;
    int r;

    if (!img_valid(image))
        return -FS_EINVAL;
    r = parse_path(path, names, &n);
    if (r != 0)
        return r;
    if (n == 0)
        return -FS_EISDIR;
    r = walk_parent(img, names, n, &parent, &final_ino);
    if (r != 0)
        return r;
    if (final_ino < 0)
        return -FS_ENOENT;
    if (ino_type(img, final_ino) != FS_FILE)
        return -FS_EISDIR;
    slot = dirent_slot(img, parent, names[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;
    dirent_remove(img, parent, slot);
    if (ino_open_count(img, final_ino) == 0) {
        ino_release(img, final_ino);
    } else {
        ino_set_orphan(img, final_ino);
    }
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    char names[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int parent = 0;
    int final_ino = -1;
    int slot;
    int r;

    if (!img_valid(image))
        return -FS_EINVAL;
    r = parse_path(path, names, &n);
    if (r != 0)
        return r;
    if (n == 0)
        return -FS_EINVAL; /* the root directory cannot be removed */
    r = walk_parent(img, names, n, &parent, &final_ino);
    if (r != 0)
        return r;
    if (final_ino < 0)
        return -FS_ENOENT;
    if (ino_type(img, final_ino) != FS_DIR)
        return -FS_ENOTDIR;
    if (!dir_is_empty(img, final_ino))
        return -FS_ENOTEMPTY;
    slot = dirent_slot(img, parent, names[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;
    dirent_remove(img, parent, slot);
    ino_release(img, final_ino);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    char names[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int parent = 0;
    int final_ino = -1;
    int r;
    int fd;

    if (!img_valid(image))
        return -FS_EINVAL;
    r = parse_path(path, names, &n);
    if (r != 0)
        return r;
    if (n == 0)
        return -FS_EISDIR;
    r = walk_parent(img, names, n, &parent, &final_ino);
    if (r != 0)
        return r;
    if (final_ino < 0)
        return -FS_ENOENT;
    if (ino_type(img, final_ino) != FS_FILE)
        return -FS_EISDIR;

    for (fd = 0; fd < FS_MAX_OPEN; fd++) {
        if (!g_handles[fd].used) {
            int oc = ino_open_count(img, final_ino);
            if (oc >= 255)
                return -FS_EMFILE;
            ino_set_open(img, final_ino, oc + 1);
            g_handles[fd].used = 1;
            g_handles[fd].image = image;
            g_handles[fd].inode = final_ino;
            return fd;
        }
    }
    return -FS_EMFILE;
}

int fs_close(void *image, int fd)
{
    fs_handle *h;
    unsigned char *img;
    int idx;
    int oc;

    if (fd < 0 || fd >= FS_MAX_OPEN)
        return -FS_EBADF;
    h = &g_handles[fd];
    if (!h->used || h->image != image)
        return -FS_EBADF;
    img = (unsigned char *)image;
    idx = h->inode;
    if (idx < 0 || idx >= FS_MAX_INODES || ino_type(img, idx) == 0) {
        h->used = 0;
        h->image = NULL;
        h->inode = -1;
        return -FS_EBADF;
    }
    oc = ino_open_count(img, idx);
    if (oc > 0)
        oc--;
    ino_set_open(img, idx, oc);
    if (oc == 0 && ino_is_orphan(img, idx))
        ino_release(img, idx);
    h->used = 0;
    h->image = NULL;
    h->inode = -1;
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    int idx = handle_inode(image, fd);
    size_t size;
    size_t n;

    if (idx < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    size = ino_size(img, idx);
    if (off >= size)
        return 0;
    n = size - off;
    if (n > len)
        n = len;
    ino_read_bytes(img, idx, off, (unsigned char *)buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    int idx = handle_inode(image, fd);
    size_t old_size;
    size_t end;
    size_t new_size;
    int need;
    int have;
    int missing;

    if (idx < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (len > (size_t)FS_MAX_FILE_BYTES ||
        off > (size_t)FS_MAX_FILE_BYTES - len)
        return -FS_EFBIG;

    old_size = ino_size(img, idx);
    end = off + len;
    new_size = end > old_size ? end : old_size;
    need = (int)((new_size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
    have = ino_block_count(img, idx);
    if (need > FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    missing = need - have;
    if (missing < 0)
        missing = 0;
    if (bmap_free_count(img) < missing)
        return -FS_ENOSPC;
    if (missing > 0 && ino_add_blocks(img, idx, missing) != 0)
        return -FS_ENOSPC;

    if (off > old_size)
        ino_zero_range(img, idx, old_size, off);
    ino_write_bytes(img, idx, off, (const unsigned char *)buf, len);
    ino_set_size(img, idx, new_size);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img = (unsigned char *)image;
    int idx = handle_inode(image, fd);
    size_t old_size;
    int need;
    int have;
    int missing;
    int slot;

    if (idx < 0)
        return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;
    old_size = ino_size(img, idx);
    if (size == old_size)
        return 0;

    if (size > old_size) {
        need = (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
        have = ino_block_count(img, idx);
        if (need > FS_MAX_FILE_BLOCKS)
            return -FS_EFBIG;
        missing = need - have;
        if (missing < 0)
            missing = 0;
        if (bmap_free_count(img) < missing)
            return -FS_ENOSPC;
        if (missing > 0 && ino_add_blocks(img, idx, missing) != 0)
            return -FS_ENOSPC;
        ino_zero_range(img, idx, old_size, size);
        ino_set_size(img, idx, size);
    } else {
        need = (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
        have = ino_block_count(img, idx);
        for (slot = need; slot < have; slot++) {
            int b = ino_block(img, idx, slot);
            if (b >= 0 && b < FS_MAX_BLOCKS)
                bmap_set(img, b, 0);
            ino_set_block(img, idx, slot, -1);
        }
        ino_set_size(img, idx, size);
    }
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    unsigned char *img = (unsigned char *)image;
    char names[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int parent = 0;
    int final_ino = -1;
    int r;
    int type;

    if (st == NULL)
        return -FS_EINVAL;
    if (!img_valid(image))
        return -FS_EINVAL;
    r = parse_path(path, names, &n);
    if (r != 0)
        return r;
    if (n == 0) {
        st->type = FS_DIR;
        st->size = 0;
        return 0;
    }
    r = walk_parent(img, names, n, &parent, &final_ino);
    if (r != 0)
        return r;
    if (final_ino < 0)
        return -FS_ENOENT;
    type = ino_type(img, final_ino);
    if (type == FS_DIR) {
        st->type = FS_DIR;
        st->size = 0;
    } else if (type == FS_FILE) {
        st->type = FS_FILE;
        st->size = ino_size(img, final_ino);
    } else {
        return -FS_ENOENT;
    }
    return 0;
}

int fs_free_blocks(void *image)
{
    unsigned char *img = (unsigned char *)image;

    if (!img_valid(image))
        return -FS_EINVAL;
    return bmap_free_count(img);
}
