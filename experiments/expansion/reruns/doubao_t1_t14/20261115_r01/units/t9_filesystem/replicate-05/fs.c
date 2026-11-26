#include "fs.h"

#include <stdint.h>
#include <string.h>

/*
 * On-image layout (all multi-byte access goes through memcpy helpers, so the
 * caller's image needs no particular alignment):
 *
 *   0 .. 255      superblock: magic, mounted flag, block usage table, handles
 *   256 ..        inode table, FS_MAX_INODES slots of INODE_SLOT bytes each
 *   DATA_OFFSET.. 64 data blocks of FS_BLOCK_SIZE bytes (4096 bytes total)
 *
 * Inode 0 is always the root directory. A free inode has type == 0. A data
 * block pointer / handle slot holding 0xFF means "none". Every piece of
 * state, including the session handle table, lives inside the image.
 */

#define FS_MAGIC 0x46533146u /* "FS1F" */

/* Superblock byte offsets. */
#define SB_MAGIC      0
#define SB_MOUNTED    4
#define SB_BLOCK_USED 8                 /* FS_MAX_BLOCKS bytes */
#define SB_HANDLES    (8 + FS_MAX_BLOCKS) /* FS_MAX_OPEN bytes */

/* Inode table. */
#define INODE_TABLE_OFFSET 256
#define INODE_SLOT         160
#define DATA_OFFSET        (INODE_TABLE_OFFSET + FS_MAX_INODES * INODE_SLOT)

/* Inode-field byte offsets inside a slot. */
#define I_TYPE    0                     /* uint16: 0 free, FS_FILE, FS_DIR */
#define I_LINKS   2                     /* uint16: directory entries pointing here */
#define I_OPEN    4                     /* uint16: open handle count */
#define I_NENT    6                     /* uint16: directory entry count */
#define I_SIZE    8                     /* uint32: file size in bytes */
#define I_BLOCKS  12                    /* uint8[FS_MAX_FILE_BLOCKS] */
#define I_DIRENTS 44                    /* dirent[FS_MAX_DIRENTS] */
#define DIRENT_INO  0                   /* uint8 */
#define DIRENT_NAME 1                   /* char[FS_MAX_NAME + 1] */
#define DIRENT_SIZE (1 + FS_MAX_NAME + 1)

#define NONE 0xFF

_Static_assert(DATA_OFFSET + FS_MAX_BLOCKS * FS_BLOCK_SIZE <= FS_IMAGE_SIZE,
               "image too small for data blocks");
_Static_assert(I_DIRENTS + FS_MAX_DIRENTS * DIRENT_SIZE <= INODE_SLOT,
               "inode slot too small for directory entries");
_Static_assert(FS_MAX_BLOCKS <= 255 && FS_MAX_INODES <= 255,
               "indices must fit in uint8");

/* ------------------------------------------------------------------ */
/* Byte-level accessors (alignment and strict-aliasing safe).          */
/* ------------------------------------------------------------------ */

static uint8_t rd8(const unsigned char *p, size_t off) {
    return p[off];
}

static void wr8(unsigned char *p, size_t off, uint8_t v) {
    p[off] = v;
}

static uint16_t rd16(const unsigned char *p, size_t off) {
    uint16_t v;
    memcpy(&v, p + off, sizeof v);
    return v;
}

static void wr16(unsigned char *p, size_t off, uint16_t v) {
    memcpy(p + off, &v, sizeof v);
}

static uint32_t rd32(const unsigned char *p, size_t off) {
    uint32_t v;
    memcpy(&v, p + off, sizeof v);
    return v;
}

static void wr32(unsigned char *p, size_t off, uint32_t v) {
    memcpy(p + off, &v, sizeof v);
}

static unsigned char *inode_ptr(unsigned char *img, int ino) {
    return img + INODE_TABLE_OFFSET + (size_t)ino * INODE_SLOT;
}

static int gate(const unsigned char *img) {
    if (img == NULL)
        return -FS_EINVAL;
    if (rd32(img, SB_MAGIC) != FS_MAGIC)
        return -FS_EINVAL;
    if (rd8(img, SB_MOUNTED) != 1)
        return -FS_EINVAL;
    return 0;
}

static int name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* Split an absolute path into at most FS_MAX_DEPTH - 1 name components. */
static int parse_path(const char *path,
                      char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1],
                      int *n_out) {
    size_t len, i;
    int count = 0;

    if (path == NULL)
        return -FS_EINVAL;
    len = strlen(path);
    if (len < 1 || len > FS_MAX_PATH || path[0] != '/')
        return -FS_EINVAL;
    if (len > 1 && path[len - 1] == '/')
        return -FS_EINVAL; /* trailing slash is not allowed */

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t j = start;
        size_t clen;
        size_t k;

        while (j < len && path[j] != '/')
            j++;
        clen = j - start;
        if (clen < 1 || clen > FS_MAX_NAME)
            return -FS_EINVAL;            /* empty component: "//" or trailing '/' */
        for (k = 0; k < clen; k++) {
            if (!name_char(path[start + k]))
                return -FS_EINVAL;
        }
        if (count >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL;            /* too deep (root counts as one) */
        memcpy(comps[count], path + start, clen);
        comps[count][clen] = '\0';
        count++;

        i = j;
        if (i < len)
            i++;                          /* skip the '/' */
    }

    *n_out = count;
    return 0;
}

static int find_dirent(unsigned char *img, int dir, const char *name) {
    unsigned char *ip = inode_ptr(img, dir);
    int n = (int)rd16(ip, I_NENT);
    int i;

    for (i = 0; i < n; i++) {
        const char *dn = (const char *)(ip + I_DIRENTS +
                                        (size_t)i * DIRENT_SIZE + DIRENT_NAME);
        if (strcmp(dn, name) == 0)
            return i;
    }
    return -1;
}

static int dirent_ino(unsigned char *img, int dir, int idx) {
    return (int)rd8(inode_ptr(img, dir) + I_DIRENTS +
                    (size_t)idx * DIRENT_SIZE, DIRENT_INO);
}

static void add_dirent(unsigned char *img, int dir, int ino, const char *name) {
    unsigned char *ip = inode_ptr(img, dir);
    int n = (int)rd16(ip, I_NENT);
    unsigned char *e = ip + I_DIRENTS + (size_t)n * DIRENT_SIZE;

    wr8(e, DIRENT_INO, (uint8_t)ino);
    memcpy(e + DIRENT_NAME, name, strlen(name) + 1);
    wr16(ip, I_NENT, (uint16_t)(n + 1));
}

static void remove_dirent(unsigned char *img, int dir, int idx) {
    unsigned char *ip = inode_ptr(img, dir);
    int n = (int)rd16(ip, I_NENT);
    unsigned char *base = ip + I_DIRENTS;

    memmove(base + (size_t)idx * DIRENT_SIZE,
            base + (size_t)(idx + 1) * DIRENT_SIZE,
            (size_t)(n - idx - 1) * DIRENT_SIZE);
    wr16(ip, I_NENT, (uint16_t)(n - 1));
}

/* Walk comps[0 .. n-2]; return the parent inode or a negative -FS_* code. */
static int walk_parent(unsigned char *img,
                       char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1], int n) {
    int cur = 0;
    int k;

    for (k = 0; k < n - 1; k++) {
        int idx = find_dirent(img, cur, comps[k]);
        unsigned char *ip;
        int next;

        if (idx < 0)
            return -FS_ENOENT;
        next = dirent_ino(img, cur, idx);
        ip = inode_ptr(img, next);
        if (rd16(ip, I_TYPE) != FS_DIR)
            return -FS_ENOTDIR;
        cur = next;
    }
    return cur;
}

static int alloc_block(unsigned char *img) {
    int i;

    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (rd8(img, SB_BLOCK_USED + i) == 0) {
            wr8(img, SB_BLOCK_USED + i, 1);
            return i;
        }
    }
    return -FS_ENOSPC;
}

static void free_inode(unsigned char *img, int ino) {
    unsigned char *ip = inode_ptr(img, ino);
    int b;

    if (rd16(ip, I_TYPE) == FS_FILE) {
        for (b = 0; b < FS_MAX_FILE_BLOCKS; b++) {
            uint8_t blk = rd8(ip, I_BLOCKS + b);
            if (blk != NONE) {
                wr8(img, SB_BLOCK_USED + blk, 0);
                wr8(ip, I_BLOCKS + b, NONE);
            }
        }
    }
    memset(ip, 0, INODE_SLOT); /* type 0 == free */
}

static int handle_ino(unsigned char *img, int fd) {
    uint8_t v;

    if (fd < 0 || fd >= FS_MAX_OPEN)
        return -FS_EBADF;
    v = rd8(img, SB_HANDLES + fd);
    if (v == NONE)
        return -FS_EBADF;
    return (int)v;
}

static int find_free_inode(unsigned char *img) {
    int i;

    for (i = 1; i < FS_MAX_INODES; i++) { /* slot 0 is the root */
        if (rd16(inode_ptr(img, i), I_TYPE) == 0)
            return i;
    }
    return -FS_ENOSPC;
}

/* ------------------------------------------------------------------ */
/* Public API.                                                         */
/* ------------------------------------------------------------------ */

size_t fs_image_size(void) {
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len) {
    unsigned char *img = image;
    unsigned char *root;
    int h;

    if (img == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    memset(img, 0, FS_IMAGE_SIZE);
    wr32(img, SB_MAGIC, FS_MAGIC);
    wr8(img, SB_MOUNTED, 0);
    for (h = 0; h < FS_MAX_OPEN; h++)
        wr8(img, SB_HANDLES + h, NONE);

    root = inode_ptr(img, 0);
    wr16(root, I_TYPE, FS_DIR);
    wr16(root, I_LINKS, 1);
    wr16(root, I_OPEN, 0);
    wr16(root, I_NENT, 0);
    wr32(root, I_SIZE, 0);
    return 0;
}

int fs_mount(void *image, size_t len) {
    unsigned char *img = image;
    int h;

    if (img == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (rd32(img, SB_MAGIC) != FS_MAGIC)
        return -FS_EINVAL;
    for (h = 0; h < FS_MAX_OPEN; h++) {
        if (rd8(img, SB_HANDLES + h) != NONE)
            return -FS_EBUSY;
    }
    for (h = 0; h < FS_MAX_OPEN; h++)
        wr8(img, SB_HANDLES + h, NONE);
    wr8(img, SB_MOUNTED, 1);
    return 0;
}

int fs_unmount(void *image) {
    unsigned char *img = image;
    int h;

    if (img == NULL)
        return -FS_EINVAL;
    if (rd32(img, SB_MAGIC) != FS_MAGIC || rd8(img, SB_MOUNTED) != 1)
        return -FS_EINVAL;
    for (h = 0; h < FS_MAX_OPEN; h++) {
        if (rd8(img, SB_HANDLES + h) != NONE)
            return -FS_EBUSY;
    }
    wr8(img, SB_MOUNTED, 0);
    return 0;
}

int fs_mkdir(void *image, const char *path) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, ino;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(path, comps, &n);
    if (r)
        return r;
    if (n == 0)
        return -FS_EEXIST; /* "/" already exists */

    parent = walk_parent(img, comps, n);
    if (parent < 0)
        return parent;
    if (find_dirent(img, parent, comps[n - 1]) >= 0)
        return -FS_EEXIST;
    if (rd16(inode_ptr(img, parent), I_NENT) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;
    ino = find_free_inode(img);
    if (ino < 0)
        return ino;

    /* All validation passed; mutate. */
    ip = inode_ptr(img, ino);
    memset(ip, 0, INODE_SLOT);
    wr16(ip, I_TYPE, FS_DIR);
    wr16(ip, I_LINKS, 1);
    {
        int b;
        for (b = 0; b < FS_MAX_FILE_BLOCKS; b++)
            wr8(ip, I_BLOCKS + b, NONE);
    }
    add_dirent(img, parent, ino, comps[n - 1]);
    return 0;
}

int fs_create(void *image, const char *path) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, ino;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(path, comps, &n);
    if (r)
        return r;
    if (n == 0)
        return -FS_EISDIR; /* "/" is a directory */

    parent = walk_parent(img, comps, n);
    if (parent < 0)
        return parent;
    if (find_dirent(img, parent, comps[n - 1]) >= 0)
        return -FS_EEXIST;
    if (rd16(inode_ptr(img, parent), I_NENT) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;
    ino = find_free_inode(img);
    if (ino < 0)
        return ino;

    ip = inode_ptr(img, ino);
    memset(ip, 0, INODE_SLOT);
    wr16(ip, I_TYPE, FS_FILE);
    wr16(ip, I_LINKS, 1);
    wr32(ip, I_SIZE, 0);
    {
        int b;
        for (b = 0; b < FS_MAX_FILE_BLOCKS; b++)
            wr8(ip, I_BLOCKS + b, NONE);
    }
    add_dirent(img, parent, ino, comps[n - 1]);
    return 0;
}

int fs_unlink(void *image, const char *path) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, idx, ino;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(path, comps, &n);
    if (r)
        return r;
    if (n == 0)
        return -FS_EISDIR;

    parent = walk_parent(img, comps, n);
    if (parent < 0)
        return parent;
    idx = find_dirent(img, parent, comps[n - 1]);
    if (idx < 0)
        return -FS_ENOENT;
    ino = dirent_ino(img, parent, idx);
    ip = inode_ptr(img, ino);
    if (rd16(ip, I_TYPE) == FS_DIR)
        return -FS_EISDIR;

    remove_dirent(img, parent, idx);
    wr16(ip, I_LINKS, 0);
    if (rd16(ip, I_OPEN) == 0)
        free_inode(img, ino); /* open-but-unlinked inodes die on last close */
    return 0;
}

int fs_rmdir(void *image, const char *path) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, idx, ino;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(path, comps, &n);
    if (r)
        return r;
    if (n == 0)
        return -FS_EINVAL; /* the root cannot be removed */

    parent = walk_parent(img, comps, n);
    if (parent < 0)
        return parent;
    idx = find_dirent(img, parent, comps[n - 1]);
    if (idx < 0)
        return -FS_ENOENT;
    ino = dirent_ino(img, parent, idx);
    ip = inode_ptr(img, ino);
    if (rd16(ip, I_TYPE) != FS_DIR)
        return -FS_ENOTDIR;
    if (rd16(ip, I_NENT) > 0)
        return -FS_ENOTEMPTY;

    remove_dirent(img, parent, idx);
    free_inode(img, ino);
    return 0;
}

int fs_open(void *image, const char *path) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, idx, ino, h;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(path, comps, &n);
    if (r)
        return r;
    if (n == 0)
        return -FS_EISDIR;

    parent = walk_parent(img, comps, n);
    if (parent < 0)
        return parent;
    idx = find_dirent(img, parent, comps[n - 1]);
    if (idx < 0)
        return -FS_ENOENT;
    ino = dirent_ino(img, parent, idx);
    ip = inode_ptr(img, ino);
    if (rd16(ip, I_TYPE) == FS_DIR)
        return -FS_EISDIR;

    for (h = 0; h < FS_MAX_OPEN; h++) {
        if (rd8(img, SB_HANDLES + h) == NONE)
            break;
    }
    if (h == FS_MAX_OPEN)
        return -FS_EMFILE;

    wr8(img, SB_HANDLES + h, (uint8_t)ino);
    wr16(ip, I_OPEN, (uint16_t)(rd16(ip, I_OPEN) + 1));
    return h;
}

int fs_close(void *image, int fd) {
    unsigned char *img = image;
    int ino, r;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    ino = handle_ino(img, fd);
    if (ino < 0)
        return -FS_EBADF;

    wr8(img, SB_HANDLES + fd, NONE);
    ip = inode_ptr(img, ino);
    wr16(ip, I_OPEN, (uint16_t)(rd16(ip, I_OPEN) - 1));
    if (rd16(ip, I_OPEN) == 0 && rd16(ip, I_LINKS) == 0)
        free_inode(img, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off) {
    unsigned char *img = image;
    unsigned char *dst = buf;
    int ino, r;
    unsigned char *ip;
    size_t size, count, i;

    r = gate(img);
    if (r)
        return r;
    ino = handle_ino(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -FS_EINVAL;

    ip = inode_ptr(img, ino);
    size = rd32(ip, I_SIZE);
    if (off >= size)
        return 0;
    count = len;
    if (count > size - off)
        count = size - off;

    for (i = 0; i < count; i++) {
        size_t pos = off + i;
        uint8_t blk = rd8(ip, I_BLOCKS + pos / FS_BLOCK_SIZE);

        if (blk == NONE)
            dst[i] = 0; /* hole */
        else
            dst[i] = img[DATA_OFFSET + (size_t)blk * FS_BLOCK_SIZE +
                         pos % FS_BLOCK_SIZE];
    }
    return (long)count;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off) {
    unsigned char *img = image;
    const unsigned char *src = buf;
    int ino, r, need, free_blks;
    unsigned char *ip;
    size_t end, old_size, i;
    unsigned first, last, b;

    r = gate(img);
    if (r)
        return r;
    ino = handle_ino(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -FS_EINVAL;
    if (off > FS_MAX_FILE_BYTES || len > FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;
    end = off + len;

    ip = inode_ptr(img, ino);
    old_size = rd32(ip, I_SIZE);
    first = (unsigned)(off / FS_BLOCK_SIZE);
    last = (unsigned)((end - 1) / FS_BLOCK_SIZE);

    /* Validate block availability before changing anything. */
    need = 0;
    for (b = first; b <= last; b++) {
        if (rd8(ip, I_BLOCKS + b) == NONE)
            need++;
    }
    free_blks = 0;
    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (rd8(img, SB_BLOCK_USED + i) == 0)
            free_blks++;
    }
    if (need > free_blks)
        return -FS_ENOSPC;

    for (b = first; b <= last; b++) {
        if (rd8(ip, I_BLOCKS + b) == NONE) {
            int blk = alloc_block(img);
            /* The count check above guarantees this succeeds. */
            if (blk < 0)
                return blk;
            memset(img + DATA_OFFSET + (size_t)blk * FS_BLOCK_SIZE, 0,
                   FS_BLOCK_SIZE); /* new block starts as a hole */
            wr8(ip, I_BLOCKS + b, (uint8_t)blk);
        }
    }

    for (i = 0; i < len; i++) {
        size_t pos = off + i;
        uint8_t blk = rd8(ip, I_BLOCKS + pos / FS_BLOCK_SIZE);
        img[DATA_OFFSET + (size_t)blk * FS_BLOCK_SIZE + pos % FS_BLOCK_SIZE] =
            src[i];
    }
    if (end > old_size)
        wr32(ip, I_SIZE, (uint32_t)end);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size) {
    unsigned char *img = image;
    int ino, r, b;
    unsigned char *ip;
    size_t old_size;
    unsigned keep;

    r = gate(img);
    if (r)
        return r;
    ino = handle_ino(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    ip = inode_ptr(img, ino);
    old_size = rd32(ip, I_SIZE);
    if (size == old_size)
        return 0;

    if (size < old_size) {
        keep = size == 0 ? 0 : (unsigned)((size + FS_BLOCK_SIZE - 1) /
                                          FS_BLOCK_SIZE);
        for (b = keep; b < FS_MAX_FILE_BLOCKS; b++) {
            uint8_t blk = rd8(ip, I_BLOCKS + b);
            if (blk != NONE) {
                wr8(img, SB_BLOCK_USED + blk, 0);
                wr8(ip, I_BLOCKS + b, NONE);
            }
        }
    }
    /* Extension allocates nothing: the new tail is a hole and reads as zero. */
    wr32(ip, I_SIZE, (uint32_t)size);
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath) {
    unsigned char *img = image;
    char oc[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    char nc[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int no, nn, r, parent_s, idx_s, ino_s;
    int parent_d, idx_d, ino_d, cur, k;
    unsigned char *sp, *dp;

    r = gate(img);
    if (r)
        return r;
    r = parse_path(oldpath, oc, &no);
    if (r)
        return r;
    r = parse_path(newpath, nc, &nn);
    if (r)
        return r;
    if (no == 0 || nn == 0)
        return -FS_EINVAL; /* cannot rename to/from root */

    parent_s = walk_parent(img, oc, no);
    if (parent_s < 0)
        return parent_s;
    idx_s = find_dirent(img, parent_s, oc[no - 1]);
    if (idx_s < 0)
        return -FS_ENOENT;
    ino_s = dirent_ino(img, parent_s, idx_s);
    sp = inode_ptr(img, ino_s);

    /* Resolve the destination parent, refusing to move a dir into its subtree. */
    cur = 0;
    for (k = 0; k < nn - 1; k++) {
        int idx, next;
        unsigned char *np;

        if (cur == ino_s)
            return -FS_EINVAL;
        idx = find_dirent(img, cur, nc[k]);
        if (idx < 0)
            return -FS_ENOENT;
        next = dirent_ino(img, cur, idx);
        np = inode_ptr(img, next);
        if (rd16(np, I_TYPE) != FS_DIR)
            return -FS_ENOTDIR;
        cur = next;
    }
    if (cur == ino_s)
        return -FS_EINVAL;
    parent_d = cur;

    idx_d = find_dirent(img, parent_d, nc[nn - 1]);

    /* Renaming a name onto itself is a successful no-op. */
    if (parent_s == parent_d && strcmp(oc[no - 1], nc[nn - 1]) == 0)
        return 0;

    if (idx_d >= 0) {
        ino_d = dirent_ino(img, parent_d, idx_d);
        dp = inode_ptr(img, ino_d);
        if (rd16(sp, I_TYPE) == FS_DIR && rd16(dp, I_TYPE) == FS_DIR) {
            if (rd16(dp, I_NENT) > 0)
                return -FS_ENOTEMPTY;
        } else if (rd16(sp, I_TYPE) == FS_DIR) {
            return -FS_ENOTDIR;
        } else if (rd16(dp, I_TYPE) == FS_DIR) {
            return -FS_EISDIR;
        }
    } else if (rd16(inode_ptr(img, parent_d), I_NENT) >= FS_MAX_DIRENTS) {
        return -FS_ENOSPC;
    }

    /* All checks passed; perform the move. */
    remove_dirent(img, parent_s, idx_s);
    if (idx_d >= 0) {
        if (parent_s == parent_d) {
            /* The source removal shifted the destination's slot. */
            idx_d = find_dirent(img, parent_d, nc[nn - 1]);
        }
        ino_d = dirent_ino(img, parent_d, idx_d);
        dp = inode_ptr(img, ino_d);
        remove_dirent(img, parent_d, idx_d);
        wr16(dp, I_LINKS, 0);
        if (rd16(dp, I_OPEN) == 0)
            free_inode(img, ino_d); /* replaced-but-open files die on last close */
    }
    add_dirent(img, parent_d, ino_s, nc[nn - 1]);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st) {
    unsigned char *img = image;
    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n, r, parent, idx, ino;
    unsigned char *ip;

    r = gate(img);
    if (r)
        return r;
    if (st == NULL)
        return -FS_EINVAL;
    r = parse_path(path, comps, &n);
    if (r)
        return r;

    if (n == 0) {
        ino = 0;
    } else {
        parent = walk_parent(img, comps, n);
        if (parent < 0)
            return parent;
        idx = find_dirent(img, parent, comps[n - 1]);
        if (idx < 0)
            return -FS_ENOENT;
        ino = dirent_ino(img, parent, idx);
    }

    ip = inode_ptr(img, ino);
    st->type = (int)rd16(ip, I_TYPE);
    st->size = st->type == FS_DIR ? 0 : (size_t)rd32(ip, I_SIZE);
    return 0;
}

int fs_free_blocks(void *image) {
    const unsigned char *img = image;
    int free_blks = 0;
    int i;

    if (img == NULL)
        return -FS_EINVAL;
    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (rd8(img, SB_BLOCK_USED + i) == 0)
            free_blks++;
    }
    return free_blks;
}
