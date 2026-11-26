#include "fs.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* On-image layout                                                           */
/* ------------------------------------------------------------------------- */

#define SB_MAGIC_OFF  0
#define SB_MAGIC_VAL  0x31534654u /* "TFS1" */

#define INODE_BASE    64
#define INODE_BYTES   48
#define DIRENT_BASE   832
#define DIRENT_BYTES  20
#define BITMAP_BASE   2752
#define DATA_BASE     2816

#define INO_TYPE      0
#define INO_SIZE      4
#define INO_LINKS     8
#define INO_BLOCKS    12

#define DE_NAME       0
#define DE_INO        16
#define DE_FREE       0xFFFFu

_Static_assert(INODE_BASE + FS_MAX_INODES * INODE_BYTES <= DIRENT_BASE,
               "inode table overlaps directory entries");
_Static_assert(DIRENT_BASE + FS_MAX_INODES * FS_MAX_DIRENTS * DIRENT_BYTES <=
                   BITMAP_BASE,
               "directory entries overlap block bitmap");
_Static_assert(BITMAP_BASE + (FS_MAX_BLOCKS + 7) / 8 <= DATA_BASE,
               "block bitmap overlaps data area");
_Static_assert(DATA_BASE + FS_MAX_BLOCKS * FS_BLOCK_SIZE <= FS_IMAGE_SIZE,
               "data area exceeds image");
_Static_assert(FS_MAX_FILE_BLOCKS <= FS_MAX_BLOCKS,
               "per-file block limit exceeds total block count");

/* ------------------------------------------------------------------------- */
/* Raw image access helpers                                                  */
/* ------------------------------------------------------------------------- */

static uint32_t get32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void put32(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, sizeof v);
}

static uint16_t get16(const unsigned char *p)
{
    uint16_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void put16(unsigned char *p, uint16_t v)
{
    memcpy(p, &v, sizeof v);
}

static int image_ok(const void *image)
{
    return image != NULL &&
           get32((const unsigned char *)image + SB_MAGIC_OFF) == SB_MAGIC_VAL;
}

static unsigned char *inode_ptr(unsigned char *img, int ino)
{
    return img + INODE_BASE + (size_t)ino * INODE_BYTES;
}

static unsigned char *dirent_ptr(unsigned char *img, int dir, int slot)
{
    size_t idx = (size_t)dir * FS_MAX_DIRENTS + (size_t)slot;
    return img + DIRENT_BASE + idx * DIRENT_BYTES;
}

/* ------------------------------------------------------------------------- */
/* Block bitmap                                                              */
/* ------------------------------------------------------------------------- */

static int block_test(const unsigned char *img, int b)
{
    return (img[BITMAP_BASE + b / 8] >> (b % 8)) & 1u;
}

static void block_mark(unsigned char *img, int b, int used)
{
    unsigned char mask = (unsigned char)(1u << (b % 8));
    unsigned char *byte = img + BITMAP_BASE + b / 8;

    if (used)
        *byte |= mask;
    else
        *byte &= (unsigned char)~mask;
}

static int block_alloc(unsigned char *img)
{
    for (int b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_test(img, b)) {
            block_mark(img, b, 1);
            memset(img + DATA_BASE + (size_t)b * FS_BLOCK_SIZE, 0, FS_BLOCK_SIZE);
            return b;
        }
    }
    return -1;
}

static int blocks_free(const unsigned char *img)
{
    int n = 0;

    for (int b = 0; b < FS_MAX_BLOCKS; b++)
        if (!block_test(img, b))
            n++;
    return n;
}

static int file_blocks(uint32_t size)
{
    return (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

static void free_inode(unsigned char *img, int ino)
{
    unsigned char *ip = inode_ptr(img, ino);
    int n = file_blocks(get32(ip + INO_SIZE));

    if (n > FS_MAX_FILE_BLOCKS)
        n = FS_MAX_FILE_BLOCKS;
    for (int i = 0; i < n; i++) {
        unsigned int b = ip[INO_BLOCKS + i];
        if (b < (unsigned int)FS_MAX_BLOCKS)
            block_mark(img, (int)b, 0);
    }
    memset(ip, 0, INODE_BYTES);
}

/* ------------------------------------------------------------------------- */
/* Path parsing                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    int ncomp; /* number of name components, 0 for "/" */
    char comp[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
} parsed_path;

static int parse_path(const char *path, parsed_path *pp)
{
    size_t len;
    size_t i;
    int n = 0;

    if (path == NULL)
        return -FS_EINVAL;

    len = strlen(path);
    if (len == 0 || len > FS_MAX_PATH)
        return -FS_EINVAL;
    if (path[0] != '/')
        return -FS_EINVAL;

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t clen;

        while (i < len && path[i] != '/') {
            unsigned char c = (unsigned char)path[i];
            int ok = (c >= (unsigned char)'A' && c <= (unsigned char)'Z') ||
                     (c >= (unsigned char)'a' && c <= (unsigned char)'z') ||
                     (c >= (unsigned char)'0' && c <= (unsigned char)'9') ||
                     c == (unsigned char)'_' || c == (unsigned char)'-';
            if (!ok)
                return -FS_EINVAL;
            i++;
        }

        clen = i - start;
        if (clen == 0 || clen > FS_MAX_NAME)
            return -FS_EINVAL;
        if (n >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL;

        memcpy(pp->comp[n], path + start, clen);
        pp->comp[n][clen] = '\0';
        n++;

        if (i < len) {
            i++; /* skip '/' */
            if (i == len)
                return -FS_EINVAL; /* trailing slash */
        }
    }

    pp->ncomp = n;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Directory helpers                                                         */
/* ------------------------------------------------------------------------- */

static int dir_lookup(unsigned char *img, int dir, const char *name, int *slot_out)
{
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        unsigned char *de = dirent_ptr(img, dir, i);

        if (get16(de + DE_INO) == DE_FREE)
            continue;
        if (strncmp((const char *)(de + DE_NAME), name, FS_MAX_NAME) == 0) {
            if (slot_out != NULL)
                *slot_out = i;
            return 1;
        }
    }
    return 0;
}

static int dir_count(unsigned char *img, int dir)
{
    int n = 0;

    for (int i = 0; i < FS_MAX_DIRENTS; i++)
        if (get16(dirent_ptr(img, dir, i) + DE_INO) != DE_FREE)
            n++;
    return n;
}

static int dir_add(unsigned char *img, int dir, const char *name, int ino)
{
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        unsigned char *de = dirent_ptr(img, dir, i);

        if (get16(de + DE_INO) == DE_FREE) {
            memset(de + DE_NAME, 0, FS_MAX_NAME + 1);
            memcpy(de + DE_NAME, name, strlen(name));
            put16(de + DE_INO, (uint16_t)ino);
            return 0;
        }
    }
    return -FS_ENOSPC;
}

static void dir_remove(unsigned char *img, int dir, int slot)
{
    unsigned char *de = dirent_ptr(img, dir, slot);

    memset(de + DE_NAME, 0, FS_MAX_NAME + 1);
    put16(de + DE_INO, (uint16_t)DE_FREE);
}

/*
 * Walk the first ncomp components of pp starting at the root.  If stop_ino is
 * non-negative and a traversed directory has that inode, the walk fails with
 * EINVAL (used to keep a rename from moving a directory inside itself).
 */
static int dir_walk(unsigned char *img, const parsed_path *pp, int ncomp,
                    int stop_ino, int *out_ino)
{
    int cur = 0;

    for (int k = 0; k < ncomp; k++) {
        int slot;
        int child;

        if (!dir_lookup(img, cur, pp->comp[k], &slot))
            return -FS_ENOENT;
        child = (int)get16(dirent_ptr(img, cur, slot) + DE_INO);
        if (get32(inode_ptr(img, child) + INO_TYPE) != (uint32_t)FS_DIR)
            return -FS_ENOTDIR;
        if (stop_ino >= 0 && child == stop_ino)
            return -FS_EINVAL;
        cur = child;
    }
    *out_ino = cur;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Inode helpers                                                             */
/* ------------------------------------------------------------------------- */

static int make_node(unsigned char *img, int parent, const char *name, int type)
{
    int slot;
    int ino;
    unsigned char *ip;

    if (dir_lookup(img, parent, name, &slot))
        return -FS_EEXIST;
    if (dir_count(img, parent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    for (ino = 1; ino < FS_MAX_INODES; ino++)
        if (get32(inode_ptr(img, ino) + INO_TYPE) == 0)
            break;
    if (ino == FS_MAX_INODES)
        return -FS_ENOSPC;

    ip = inode_ptr(img, ino);
    memset(ip, 0, INODE_BYTES);
    put32(ip + INO_TYPE, (uint32_t)type);
    put32(ip + INO_SIZE, 0);
    put32(ip + INO_LINKS, 1);

    if (dir_add(img, parent, name, ino) != 0) {
        memset(ip, 0, INODE_BYTES);
        return -FS_ENOSPC;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Open handle table (session state, not part of the image)                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    int used;
    int fd; /* value handed to the caller; never reused after close */
    int ino;
    void *image;
} handle_slot;

static handle_slot g_handles[FS_MAX_OPEN];
static int g_next_fd;

static int any_handle_open(void)
{
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (g_handles[i].used)
            return 1;
    return 0;
}

static int handles_on_inode(const void *image, int ino)
{
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (g_handles[i].used && g_handles[i].image == image &&
            g_handles[i].ino == ino)
            return 1;
    return 0;
}

static int fd_to_inode(const void *image, int fd)
{
    if (fd < 0)
        return -1;
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (g_handles[i].used && g_handles[i].fd == fd &&
            g_handles[i].image == image)
            return g_handles[i].ino;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* File byte-range helpers                                                   */
/* ------------------------------------------------------------------------- */

static void file_zero(unsigned char *img, const unsigned char *ip,
                      size_t off, size_t len)
{
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        int bi = (int)(pos / FS_BLOCK_SIZE);
        size_t bo = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;

        if (chunk > len - done)
            chunk = len - done;
        memset(img + DATA_BASE + (size_t)ip[INO_BLOCKS + bi] * FS_BLOCK_SIZE + bo,
               0, chunk);
        done += chunk;
    }
}

static void file_store(unsigned char *img, const unsigned char *ip,
                       size_t off, const unsigned char *src, size_t len)
{
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        int bi = (int)(pos / FS_BLOCK_SIZE);
        size_t bo = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;

        if (chunk > len - done)
            chunk = len - done;
        memcpy(img + DATA_BASE + (size_t)ip[INO_BLOCKS + bi] * FS_BLOCK_SIZE + bo,
               src + done, chunk);
        done += chunk;
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    unsigned char *img = (unsigned char *)image;

    if (img == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    /* A fresh image invalidates any handle the caller still held on it. */
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (g_handles[i].used && g_handles[i].image == image) {
            g_handles[i].used = 0;
            g_handles[i].image = NULL;
        }
    }

    memset(img, 0, FS_IMAGE_SIZE);
    put32(img + SB_MAGIC_OFF, SB_MAGIC_VAL);

    put32(inode_ptr(img, 0) + INO_TYPE, (uint32_t)FS_DIR);
    put32(inode_ptr(img, 0) + INO_SIZE, 0);
    put32(inode_ptr(img, 0) + INO_LINKS, 1);

    for (int d = 0; d < FS_MAX_INODES; d++)
        for (int s = 0; s < FS_MAX_DIRENTS; s++)
            put16(dirent_ptr(img, d, s) + DE_INO, (uint16_t)DE_FREE);

    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (!image_ok(image))
        return -FS_EINVAL;
    if (get32(inode_ptr((unsigned char *)image, 0) + INO_TYPE) != (uint32_t)FS_DIR)
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image)
{
    if (!image_ok(image))
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    return 0;
}

static int create_node(void *image, const char *path, int type)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path pp;
    int parent;
    int rc;

    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(path, &pp);
    if (rc != 0)
        return rc;
    if (pp.ncomp == 0)
        return -FS_EEXIST;
    rc = dir_walk(img, &pp, pp.ncomp - 1, -1, &parent);
    if (rc != 0)
        return rc;
    return make_node(img, parent, pp.comp[pp.ncomp - 1], type);
}

int fs_mkdir(void *image, const char *path)
{
    return create_node(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return create_node(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path pp;
    int parent;
    int slot;
    int ino;
    int rc;

    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(path, &pp);
    if (rc != 0)
        return rc;
    if (pp.ncomp == 0)
        return -FS_EISDIR;

    rc = dir_walk(img, &pp, pp.ncomp - 1, -1, &parent);
    if (rc != 0)
        return rc;
    if (!dir_lookup(img, parent, pp.comp[pp.ncomp - 1], &slot))
        return -FS_ENOENT;

    ino = (int)get16(dirent_ptr(img, parent, slot) + DE_INO);
    if (get32(inode_ptr(img, ino) + INO_TYPE) != (uint32_t)FS_FILE)
        return -FS_EISDIR;

    dir_remove(img, parent, slot);
    put32(inode_ptr(img, ino) + INO_LINKS, 0);
    if (!handles_on_inode(image, ino))
        free_inode(img, ino);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path pp;
    int parent;
    int slot;
    int ino;
    int rc;

    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(path, &pp);
    if (rc != 0)
        return rc;
    if (pp.ncomp == 0)
        return -FS_EINVAL;

    rc = dir_walk(img, &pp, pp.ncomp - 1, -1, &parent);
    if (rc != 0)
        return rc;
    if (!dir_lookup(img, parent, pp.comp[pp.ncomp - 1], &slot))
        return -FS_ENOENT;

    ino = (int)get16(dirent_ptr(img, parent, slot) + DE_INO);
    if (get32(inode_ptr(img, ino) + INO_TYPE) != (uint32_t)FS_DIR)
        return -FS_ENOTDIR;
    if (dir_count(img, ino) != 0)
        return -FS_ENOTEMPTY;

    dir_remove(img, parent, slot);
    free_inode(img, ino);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path pp;
    int parent;
    int slot;
    int ino;
    int fd;
    int rc;

    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(path, &pp);
    if (rc != 0)
        return rc;
    if (pp.ncomp == 0)
        return -FS_EISDIR;

    rc = dir_walk(img, &pp, pp.ncomp - 1, -1, &parent);
    if (rc != 0)
        return rc;
    if (!dir_lookup(img, parent, pp.comp[pp.ncomp - 1], &slot))
        return -FS_ENOENT;

    ino = (int)get16(dirent_ptr(img, parent, slot) + DE_INO);
    if (get32(inode_ptr(img, ino) + INO_TYPE) != (uint32_t)FS_FILE)
        return -FS_EISDIR;

    for (fd = 0; fd < FS_MAX_OPEN; fd++)
        if (!g_handles[fd].used)
            break;
    if (fd == FS_MAX_OPEN)
        return -FS_EMFILE;

    if (g_next_fd < 0)
        g_next_fd = 0;
    g_handles[fd].used = 1;
    g_handles[fd].fd = g_next_fd++;
    g_handles[fd].ino = ino;
    g_handles[fd].image = image;
    return g_handles[fd].fd;
}

int fs_close(void *image, int fd)
{
    unsigned char *img = (unsigned char *)image;
    int slot;
    int ino;

    if (!image_ok(image))
        return -FS_EINVAL;
    if (fd < 0)
        return -FS_EBADF;
    for (slot = 0; slot < FS_MAX_OPEN; slot++)
        if (g_handles[slot].used && g_handles[slot].fd == fd &&
            g_handles[slot].image == image)
            break;
    if (slot == FS_MAX_OPEN)
        return -FS_EBADF;

    ino = g_handles[slot].ino;
    g_handles[slot].used = 0;
    g_handles[slot].image = NULL;

    if (!handles_on_inode(image, ino) &&
        get32(inode_ptr(img, ino) + INO_LINKS) == 0)
        free_inode(img, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    unsigned char *dst = (unsigned char *)buf;
    unsigned char *ip;
    size_t size;
    size_t n;
    size_t done = 0;
    int ino;

    if (!image_ok(image))
        return -(long)FS_EINVAL;
    ino = fd_to_inode(image, fd);
    if (ino < 0)
        return -(long)FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -(long)FS_EINVAL;

    ip = inode_ptr(img, ino);
    size = (size_t)get32(ip + INO_SIZE);
    if (off >= size)
        return 0;
    n = size - off;
    if (n > len)
        n = len;

    while (done < n) {
        size_t pos = off + done;
        int bi = (int)(pos / FS_BLOCK_SIZE);
        size_t bo = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;

        if (chunk > n - done)
            chunk = n - done;
        memcpy(dst + done,
               img + DATA_BASE + (size_t)ip[INO_BLOCKS + bi] * FS_BLOCK_SIZE + bo,
               chunk);
        done += chunk;
    }
    if (n > (size_t)LONG_MAX)
        return -(long)FS_EFBIG;
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    const unsigned char *src = (const unsigned char *)buf;
    unsigned char *ip;
    uint32_t old_size;
    uint32_t new_size;
    size_t end;
    int old_blocks;
    int new_blocks;
    int need;
    int ino;

    if (!image_ok(image))
        return -(long)FS_EINVAL;
    ino = fd_to_inode(image, fd);
    if (ino < 0)
        return -(long)FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -(long)FS_EINVAL;
    if (off > (size_t)FS_MAX_FILE_BYTES ||
        len > (size_t)FS_MAX_FILE_BYTES - off)
        return -(long)FS_EFBIG;

    ip = inode_ptr(img, ino);
    old_size = get32(ip + INO_SIZE);
    end = off + len;
    new_size = old_size;
    if (end > (size_t)new_size)
        new_size = (uint32_t)end;

    old_blocks = file_blocks(old_size);
    new_blocks = file_blocks(new_size);
    need = new_blocks - old_blocks;
    if (need > 0 && blocks_free(img) < need)
        return -(long)FS_ENOSPC;

    for (int i = old_blocks; i < new_blocks; i++) {
        int b = block_alloc(img);

        if (b < 0)
            return -(long)FS_ENOSPC; /* unreachable after the check above */
        ip[INO_BLOCKS + i] = (unsigned char)b;
    }

    if (off > (size_t)old_size)
        file_zero(img, ip, (size_t)old_size, off - (size_t)old_size);
    file_store(img, ip, off, src, len);

    /* Keep the invariant that bytes past EOF inside allocated blocks are 0. */
    if ((size_t)new_size < (size_t)new_blocks * FS_BLOCK_SIZE)
        file_zero(img, ip, (size_t)new_size,
                  (size_t)new_blocks * FS_BLOCK_SIZE - (size_t)new_size);

    put32(ip + INO_SIZE, new_size);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img = (unsigned char *)image;
    unsigned char *ip;
    uint32_t old_size;
    int old_blocks;
    int new_blocks;
    int ino;

    if (!image_ok(image))
        return -FS_EINVAL;
    ino = fd_to_inode(image, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    ip = inode_ptr(img, ino);
    old_size = get32(ip + INO_SIZE);
    if ((size_t)old_size == size)
        return 0;

    old_blocks = file_blocks(old_size);
    new_blocks = file_blocks((uint32_t)size);

    if (size < (size_t)old_size) {
        if (size % FS_BLOCK_SIZE != 0)
            file_zero(img, ip, size,
                      (size_t)new_blocks * FS_BLOCK_SIZE - size);
        for (int i = new_blocks; i < old_blocks; i++) {
            unsigned int b = ip[INO_BLOCKS + i];

            if (b < (unsigned int)FS_MAX_BLOCKS)
                block_mark(img, (int)b, 0);
        }
        put32(ip + INO_SIZE, (uint32_t)size);
    } else {
        int need = new_blocks - old_blocks;

        if (need > 0 && blocks_free(img) < need)
            return -FS_ENOSPC;
        for (int i = old_blocks; i < new_blocks; i++) {
            int b = block_alloc(img);

            if (b < 0)
                return -FS_ENOSPC; /* unreachable after the check above */
            ip[INO_BLOCKS + i] = (unsigned char)b;
        }
        if (size > (size_t)old_size)
            file_zero(img, ip, (size_t)old_size, size - (size_t)old_size);
        put32(ip + INO_SIZE, (uint32_t)size);
    }
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path op;
    parsed_path np;
    unsigned char *oip;
    int oparent;
    int nparent;
    int oslot;
    int nslot;
    int oino;
    int dino;
    int stop;
    int rc;

    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(oldpath, &op);
    if (rc != 0)
        return rc;
    rc = parse_path(newpath, &np);
    if (rc != 0)
        return rc;
    if (op.ncomp == 0 || np.ncomp == 0)
        return -FS_EINVAL;

    rc = dir_walk(img, &op, op.ncomp - 1, -1, &oparent);
    if (rc != 0)
        return rc;
    if (!dir_lookup(img, oparent, op.comp[op.ncomp - 1], &oslot))
        return -FS_ENOENT;

    oino = (int)get16(dirent_ptr(img, oparent, oslot) + DE_INO);
    oip = inode_ptr(img, oino);
    stop = (get32(oip + INO_TYPE) == (uint32_t)FS_DIR) ? oino : -1;

    rc = dir_walk(img, &np, np.ncomp - 1, stop, &nparent);
    if (rc != 0)
        return rc;

    if (dir_lookup(img, nparent, np.comp[np.ncomp - 1], &nslot)) {
        dino = (int)get16(dirent_ptr(img, nparent, nslot) + DE_INO);
        if (dino == oino)
            return 0; /* same object, same path */
        return -FS_EEXIST;
    }

    if (nparent != oparent && dir_count(img, nparent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    dir_remove(img, oparent, oslot);
    rc = dir_add(img, nparent, np.comp[np.ncomp - 1], oino);
    if (rc != 0)
        return rc; /* unreachable: space was checked above */
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    unsigned char *img = (unsigned char *)image;
    parsed_path pp;
    unsigned char *ip;
    int parent;
    int slot;
    int ino;
    int rc;

    if (st == NULL)
        return -FS_EINVAL;
    if (!image_ok(image))
        return -FS_EINVAL;
    rc = parse_path(path, &pp);
    if (rc != 0)
        return rc;
    if (pp.ncomp == 0) {
        st->type = FS_DIR;
        st->size = 0;
        return 0;
    }

    rc = dir_walk(img, &pp, pp.ncomp - 1, -1, &parent);
    if (rc != 0)
        return rc;
    if (!dir_lookup(img, parent, pp.comp[pp.ncomp - 1], &slot))
        return -FS_ENOENT;

    ino = (int)get16(dirent_ptr(img, parent, slot) + DE_INO);
    ip = inode_ptr(img, ino);
    st->type = (int)get32(ip + INO_TYPE);
    st->size = (size_t)get32(ip + INO_SIZE);
    if (st->type == FS_DIR)
        st->size = 0;
    return 0;
}

int fs_free_blocks(void *image)
{
    if (!image_ok(image))
        return -FS_EINVAL;
    return blocks_free((const unsigned char *)image);
}
