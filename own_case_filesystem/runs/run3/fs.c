#include <stddef.h>
#include <string.h>

#include "fs.h"

/* ------------------------------------------------------------------------- */
/* On-image layout                                                           */
/*                                                                           */
/*   0    .. 3     magic                                                     */
/*   4    .. 11    data-block bitmap (64 bits)                               */
/*   64   .. 831   inode table, FS_MAX_INODES * 48 bytes                     */
/*   832  .. 3135  per-inode directory tables, 16 * (6 * 24) bytes           */
/*   3136 .. 3199  open-handle table, FS_MAX_OPEN * 8 bytes                  */
/*   4096 .. 8191  data blocks, FS_MAX_BLOCKS * FS_BLOCK_SIZE bytes          */
/* ------------------------------------------------------------------------- */

#define FS_MAGIC 0x4D465331u /* "MFS1" */

#define SB_MAGIC_OFF 0
#define BITMAP_OFF   4

#define INODE_OFF   64
#define INODE_SIZE  48
#define IN_TYPE      0
#define IN_LINKED    1
#define IN_SIZE      4
#define IN_BLOCKS    8

#define DIR_OFF     832
#define DIRENT_SIZE  24
#define DIRENT_NAME   0
#define DIRENT_INO   16
#define DIR_BYTES   (FS_MAX_DIRENTS * DIRENT_SIZE)

#define HANDLE_OFF 3136
#define HANDLE_SIZE   8
#define HANDLE_INO    0
#define HANDLE_GEN    4

#define DATA_OFF   4096

/* Components below the root; the root itself counts against FS_MAX_DEPTH. */
#define MAX_COMP (FS_MAX_DEPTH - 1)

_Static_assert(INODE_OFF + FS_MAX_INODES * INODE_SIZE == DIR_OFF,
               "inode table layout");
_Static_assert(DIR_OFF + FS_MAX_INODES * DIR_BYTES == HANDLE_OFF,
               "directory table layout");
_Static_assert(HANDLE_OFF + FS_MAX_OPEN * HANDLE_SIZE <= DATA_OFF,
               "handle table layout");
_Static_assert(DATA_OFF + FS_MAX_BLOCKS * FS_BLOCK_SIZE == FS_IMAGE_SIZE,
               "data area layout");

/* ------------------------------------------------------------------------- */
/* Little-endian byte helpers                                                */
/* ------------------------------------------------------------------------- */

static unsigned load_u32(const unsigned char *p)
{
    return (unsigned)p[0]
         | ((unsigned)p[1] << 8)
         | ((unsigned)p[2] << 16)
         | ((unsigned)p[3] << 24);
}

static void store_u32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

/* ------------------------------------------------------------------------- */
/* Image area accessors                                                      */
/* ------------------------------------------------------------------------- */

static unsigned char *inode_mut(unsigned char *img, int i)
{
    return img + INODE_OFF + (size_t)i * (size_t)INODE_SIZE;
}

static const unsigned char *inode_c(const unsigned char *img, int i)
{
    return img + INODE_OFF + (size_t)i * (size_t)INODE_SIZE;
}

static int inode_type(const unsigned char *img, int i)
{
    return (int)inode_c(img, i)[IN_TYPE];
}

static size_t inode_size(const unsigned char *img, int i)
{
    return (size_t)load_u32(inode_c(img, i) + IN_SIZE);
}

static unsigned char *dirent_mut(unsigned char *img, int d, int k)
{
    return img + DIR_OFF + (size_t)d * (size_t)DIR_BYTES
               + (size_t)k * (size_t)DIRENT_SIZE;
}

static const unsigned char *dirent_c(const unsigned char *img, int d, int k)
{
    return img + DIR_OFF + (size_t)d * (size_t)DIR_BYTES
               + (size_t)k * (size_t)DIRENT_SIZE;
}

static unsigned char *handle_mut(unsigned char *img, int slot)
{
    return img + HANDLE_OFF + (size_t)slot * (size_t)HANDLE_SIZE;
}

static const unsigned char *handle_c(const unsigned char *img, int slot)
{
    return img + HANDLE_OFF + (size_t)slot * (size_t)HANDLE_SIZE;
}

static unsigned char *block_data(unsigned char *img, int b)
{
    return img + DATA_OFF + (size_t)b * (size_t)FS_BLOCK_SIZE;
}

/* ------------------------------------------------------------------------- */
/* Data-block bitmap                                                         */
/* ------------------------------------------------------------------------- */

static int block_is_used(const unsigned char *img, int b)
{
    return (int)((img[BITMAP_OFF + (b >> 3)] >> (b & 7)) & 1u);
}

static void block_set_used(unsigned char *img, int b, int used)
{
    unsigned char *p = img + BITMAP_OFF + (b >> 3);
    unsigned char mask = (unsigned char)(1u << (b & 7));

    if (used)
        *p = (unsigned char)(*p | mask);
    else
        *p = (unsigned char)(*p & (unsigned char)~mask);
}

static int free_block_count(const unsigned char *img)
{
    int n = 0;
    int b;

    for (b = 0; b < FS_MAX_BLOCKS; b++)
        if (!block_is_used(img, b))
            n++;
    return n;
}

static int block_alloc(unsigned char *img)
{
    int b;

    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_is_used(img, b)) {
            block_set_used(img, b, 1);
            memset(block_data(img, b), 0, (size_t)FS_BLOCK_SIZE);
            return b;
        }
    }
    return -1;
}

static void block_release(unsigned char *img, int b)
{
    if (b < 0 || b >= FS_MAX_BLOCKS)
        return;
    memset(block_data(img, b), 0, (size_t)FS_BLOCK_SIZE);
    block_set_used(img, b, 0);
}

/* ------------------------------------------------------------------------- */
/* Directory entries                                                         */
/* ------------------------------------------------------------------------- */

static int name_eq(const unsigned char *de, const char *name)
{
    int i;

    for (i = 0; i <= FS_MAX_NAME; i++) {
        unsigned char a = de[DIRENT_NAME + i];
        unsigned char b = (unsigned char)name[i];

        if (a != b)
            return 0;
        if (a == 0)
            return 1;
    }
    return 0;
}

/* Returns the inode index for NAME, or -1. */
static int dir_find(const unsigned char *img, int d, const char *name)
{
    int k;

    for (k = 0; k < FS_MAX_DIRENTS; k++) {
        const unsigned char *de = dirent_c(img, d, k);
        unsigned ino1 = de[DIRENT_INO];

        if (ino1 == 0 || ino1 > (unsigned)FS_MAX_INODES)
            continue;
        if (name_eq(de, name))
            return (int)ino1 - 1;
    }
    return -1;
}

static int dir_full(const unsigned char *img, int d)
{
    int k;

    for (k = 0; k < FS_MAX_DIRENTS; k++)
        if (dirent_c(img, d, k)[DIRENT_INO] == 0)
            return 0;
    return 1;
}

static int dir_is_empty(const unsigned char *img, int d)
{
    int k;

    for (k = 0; k < FS_MAX_DIRENTS; k++)
        if (dirent_c(img, d, k)[DIRENT_INO] != 0)
            return 0;
    return 1;
}

static int dir_add(unsigned char *img, int d, const char *name, int ino)
{
    int k;

    if (ino < 0 || ino >= FS_MAX_INODES)
        return -FS_EINVAL;
    for (k = 0; k < FS_MAX_DIRENTS; k++) {
        unsigned char *de = dirent_mut(img, d, k);
        size_t n = 0;

        if (de[DIRENT_INO] != 0)
            continue;
        memset(de, 0, (size_t)DIRENT_SIZE);
        while (n < (size_t)FS_MAX_NAME && name[n] != '\0')
            n++;
        memcpy(de + DIRENT_NAME, name, n);
        de[DIRENT_INO] = (unsigned char)(ino + 1);
        return 0;
    }
    return -FS_ENOSPC;
}

static int dir_remove(unsigned char *img, int d, const char *name)
{
    int k;

    for (k = 0; k < FS_MAX_DIRENTS; k++) {
        unsigned char *de = dirent_mut(img, d, k);
        unsigned ino1 = de[DIRENT_INO];

        if (ino1 == 0 || ino1 > (unsigned)FS_MAX_INODES)
            continue;
        if (name_eq(de, name)) {
            memset(de, 0, (size_t)DIRENT_SIZE);
            return 0;
        }
    }
    return -FS_ENOENT;
}

/* ------------------------------------------------------------------------- */
/* Inodes                                                                    */
/* ------------------------------------------------------------------------- */

static int blocks_for_size(size_t size)
{
    return (int)((size + (size_t)FS_BLOCK_SIZE - 1) / (size_t)FS_BLOCK_SIZE);
}

static void inode_clear(unsigned char *img, int i)
{
    unsigned char *ip = inode_mut(img, i);

    memset(ip, 0, (size_t)INODE_SIZE);
    memset(ip + IN_BLOCKS, 0xFF, (size_t)FS_MAX_FILE_BLOCKS);
    memset(img + DIR_OFF + (size_t)i * (size_t)DIR_BYTES, 0,
           (size_t)DIR_BYTES);
}

static void inode_release_blocks(unsigned char *img, int i)
{
    unsigned char *ip = inode_mut(img, i);
    int k;

    for (k = 0; k < FS_MAX_FILE_BLOCKS; k++) {
        unsigned b = ip[IN_BLOCKS + k];

        if (b != 0xFFu) {
            if (b < (unsigned)FS_MAX_BLOCKS)
                block_release(img, (int)b);
            ip[IN_BLOCKS + k] = 0xFFu;
        }
    }
}

static void inode_free(unsigned char *img, int i)
{
    inode_release_blocks(img, i);
    inode_clear(img, i);
}

/* Root is inode 0 and is never allocated or freed. */
static int inode_alloc(unsigned char *img, int type)
{
    int i;

    for (i = 1; i < FS_MAX_INODES; i++) {
        if (inode_type(img, i) == 0) {
            unsigned char *ip;

            inode_clear(img, i);
            ip = inode_mut(img, i);
            ip[IN_TYPE] = (unsigned char)type;
            ip[IN_LINKED] = 1;
            return i;
        }
    }
    return -1;
}

/* Number of block-map slots in [0, new_nb) that still need a block. */
static int file_need_blocks(const unsigned char *ip, int new_nb)
{
    int need = 0;
    int k;

    for (k = 0; k < new_nb; k++)
        if (ip[IN_BLOCKS + k] == 0xFFu)
            need++;
    return need;
}

static int file_fill_blocks(unsigned char *img, int ino, int new_nb)
{
    unsigned char *ip = inode_mut(img, ino);
    int k;

    for (k = 0; k < new_nb; k++) {
        if (ip[IN_BLOCKS + k] == 0xFFu) {
            int b = block_alloc(img);

            if (b < 0)
                return -1;
            ip[IN_BLOCKS + k] = (unsigned char)b;
        }
    }
    return 0;
}

/* Zero the logical range [from, from+len) of an inode's byte sequence. */
static void file_zero(unsigned char *img, int ino, size_t from, size_t len)
{
    const unsigned char *ip = inode_c(img, ino);
    size_t done = 0;

    while (done < len) {
        size_t pos = from + done;
        size_t bi = pos / (size_t)FS_BLOCK_SIZE;
        size_t bo = pos % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - bo;

        if (chunk > len - done)
            chunk = len - done;
        if (bi < (size_t)FS_MAX_FILE_BLOCKS) {
            unsigned b = ip[IN_BLOCKS + bi];

            if (b < (unsigned)FS_MAX_BLOCKS)
                memset(block_data(img, (int)b) + bo, 0, chunk);
        }
        done += chunk;
    }
}

/* ------------------------------------------------------------------------- */
/* Handles                                                                   */
/*                                                                           */
/* A handle is (generation * FS_MAX_OPEN + slot), with the generation kept   */
/* in the image so that a closed handle never becomes valid again when its   */
/* slot is reused.                                                           */
/* ------------------------------------------------------------------------- */

static int any_handle_open(const unsigned char *img)
{
    int s;

    for (s = 0; s < FS_MAX_OPEN; s++)
        if (handle_c(img, s)[HANDLE_INO] != 0)
            return 1;
    return 0;
}

static int inode_has_handle(const unsigned char *img, int ino)
{
    unsigned char want = (unsigned char)(ino + 1);
    int s;

    for (s = 0; s < FS_MAX_OPEN; s++)
        if (handle_c(img, s)[HANDLE_INO] == want)
            return 1;
    return 0;
}

/* Inode index behind a live file handle, or -1 if FD is not valid. */
static int handle_inode(const unsigned char *img, int fd)
{
    int slot;
    unsigned gen;
    const unsigned char *h;
    int ino;

    if (fd < 0)
        return -1;
    slot = fd % FS_MAX_OPEN;
    gen = (unsigned)fd / (unsigned)FS_MAX_OPEN;
    h = handle_c(img, slot);
    if (h[HANDLE_INO] == 0)
        return -1;
    if (load_u32(h + HANDLE_GEN) != gen)
        return -1;
    ino = (int)h[HANDLE_INO] - 1;
    if (ino < 0 || ino >= FS_MAX_INODES)
        return -1;
    if (inode_type(img, ino) != FS_FILE)
        return -1;
    return ino;
}

/* ------------------------------------------------------------------------- */
/* Path parsing                                                              */
/* ------------------------------------------------------------------------- */

static int name_char_ok(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return 1;
    if (c >= 'a' && c <= 'z')
        return 1;
    if (c >= '0' && c <= '9')
        return 1;
    return c == '_' || c == '-';
}

/*
 * Split an absolute path into components below the root.  On success
 * *ncomp is 0 for "/" and comps[0..*ncomp-1] hold the NUL-terminated names.
 */
static int parse_path(const char *path, int *ncomp,
                      char comps[MAX_COMP][FS_MAX_NAME + 1])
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
        size_t cl;

        while (i < len && path[i] != '/') {
            if (!name_char_ok((unsigned char)path[i]))
                return -FS_EINVAL;
            i++;
        }
        cl = i - start;
        if (cl == 0 || cl > (size_t)FS_MAX_NAME)
            return -FS_EINVAL;
        if (i < len) {
            /* path[i] is '/': a trailing slash is malformed. */
            if (i + 1 == len)
                return -FS_EINVAL;
            i++;
        }
        if (n >= MAX_COMP)
            return -FS_EINVAL;
        memcpy(comps[n], path + start, cl);
        comps[n][cl] = '\0';
        n++;
    }
    *ncomp = n;
    return 0;
}

/*
 * Walk all but the last component.  Returns 0 and sets *parent and *final
 * (the final inode index, or -1 if the final name is free), or a negative
 * error code.
 */
static int resolve_parent(unsigned char *img,
                          char comps[MAX_COMP][FS_MAX_NAME + 1],
                          int ncomp, int *parent, int *final)
{
    int cur = 0;
    int k;

    for (k = 0; k + 1 < ncomp; k++) {
        int ino = dir_find(img, cur, comps[k]);

        if (ino < 0)
            return -FS_ENOENT;
        if (inode_type(img, ino) != FS_DIR)
            return -FS_ENOTDIR;
        cur = ino;
    }
    *parent = cur;
    *final = dir_find(img, cur, comps[ncomp - 1]);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

size_t fs_image_size(void)
{
    return (size_t)FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    unsigned char *img;
    int i;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    memset(img, 0, (size_t)FS_IMAGE_SIZE);
    store_u32(img + SB_MAGIC_OFF, FS_MAGIC);
    for (i = 0; i < FS_MAX_INODES; i++)
        inode_clear(img, i);
    inode_mut(img, 0)[IN_TYPE] = FS_DIR;
    inode_mut(img, 0)[IN_LINKED] = 1;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    unsigned char *img;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    if (load_u32(img + SB_MAGIC_OFF) != FS_MAGIC)
        return -FS_EINVAL;
    if (any_handle_open(img))
        return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image)
{
    unsigned char *img;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    if (any_handle_open(img))
        return -FS_EBUSY;
    return 0;
}

static int make_entry(void *image, const char *path, int type)
{
    unsigned char *img;
    char comps[MAX_COMP][FS_MAX_NAME + 1];
    int ncomp = 0;
    int parent = 0;
    int final = -1;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    rc = parse_path(path, &ncomp, comps);
    if (rc != 0)
        return rc;
    if (ncomp == 0)
        return -FS_EEXIST;
    rc = resolve_parent(img, comps, ncomp, &parent, &final);
    if (rc != 0)
        return rc;
    if (final >= 0)
        return -FS_EEXIST;
    if (dir_full(img, parent))
        return -FS_ENOSPC;
    ino = inode_alloc(img, type);
    if (ino < 0)
        return -FS_ENOSPC;
    rc = dir_add(img, parent, comps[ncomp - 1], ino);
    if (rc != 0) {
        inode_free(img, ino);
        return rc;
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
    unsigned char *img;
    char comps[MAX_COMP][FS_MAX_NAME + 1];
    int ncomp = 0;
    int parent = 0;
    int final = -1;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    rc = parse_path(path, &ncomp, comps);
    if (rc != 0)
        return rc;
    if (ncomp == 0)
        return -FS_EISDIR;
    rc = resolve_parent(img, comps, ncomp, &parent, &final);
    if (rc != 0)
        return rc;
    if (final < 0)
        return -FS_ENOENT;
    if (inode_type(img, final) != FS_FILE)
        return -FS_EISDIR;
    rc = dir_remove(img, parent, comps[ncomp - 1]);
    if (rc != 0)
        return rc;
    inode_mut(img, final)[IN_LINKED] = 0;
    if (!inode_has_handle(img, final))
        inode_free(img, final);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img;
    char comps[MAX_COMP][FS_MAX_NAME + 1];
    int ncomp = 0;
    int parent = 0;
    int final = -1;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    rc = parse_path(path, &ncomp, comps);
    if (rc != 0)
        return rc;
    if (ncomp == 0)
        return -FS_EINVAL;
    rc = resolve_parent(img, comps, ncomp, &parent, &final);
    if (rc != 0)
        return rc;
    if (final < 0)
        return -FS_ENOENT;
    if (inode_type(img, final) != FS_DIR)
        return -FS_ENOTDIR;
    if (!dir_is_empty(img, final))
        return -FS_ENOTEMPTY;
    rc = dir_remove(img, parent, comps[ncomp - 1]);
    if (rc != 0)
        return rc;
    inode_free(img, final);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img;
    char comps[MAX_COMP][FS_MAX_NAME + 1];
    int ncomp = 0;
    int parent = 0;
    int final = -1;
    int slot = -1;
    unsigned char *h;
    unsigned gen;
    int s;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    rc = parse_path(path, &ncomp, comps);
    if (rc != 0)
        return rc;
    if (ncomp == 0)
        return -FS_EISDIR;
    rc = resolve_parent(img, comps, ncomp, &parent, &final);
    if (rc != 0)
        return rc;
    if (final < 0)
        return -FS_ENOENT;
    if (inode_type(img, final) != FS_FILE)
        return -FS_EISDIR;
    for (s = 0; s < FS_MAX_OPEN; s++) {
        if (handle_c(img, s)[HANDLE_INO] == 0) {
            slot = s;
            break;
        }
    }
    if (slot < 0)
        return -FS_EMFILE;
    h = handle_mut(img, slot);
    gen = (load_u32(h + HANDLE_GEN) + 1u) & 0x0FFFFFFFu;
    store_u32(h + HANDLE_GEN, gen);
    h[HANDLE_INO] = (unsigned char)(final + 1);
    return (int)(gen * (unsigned)FS_MAX_OPEN + (unsigned)slot);
}

int fs_close(void *image, int fd)
{
    unsigned char *img;
    int ino;
    int slot;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    ino = handle_inode(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    slot = fd % FS_MAX_OPEN;
    handle_mut(img, slot)[HANDLE_INO] = 0;
    if (inode_mut(img, ino)[IN_LINKED] == 0 &&
        !inode_has_handle(img, ino))
        inode_free(img, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    unsigned char *img;
    const unsigned char *ip;
    unsigned char *dst;
    size_t size;
    size_t n;
    size_t done = 0;
    int ino;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    ino = handle_inode(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    ip = inode_c(img, ino);
    size = (size_t)load_u32(ip + IN_SIZE);
    if (off >= size)
        return 0;
    n = len;
    if (n > size - off)
        n = size - off;

    dst = (unsigned char *)buf;
    while (done < n) {
        size_t pos = off + done;
        size_t bi = pos / (size_t)FS_BLOCK_SIZE;
        size_t bo = pos % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - bo;
        unsigned b = 0xFFu;

        if (chunk > n - done)
            chunk = n - done;
        if (bi < (size_t)FS_MAX_FILE_BLOCKS)
            b = ip[IN_BLOCKS + bi];
        if (b < (unsigned)FS_MAX_BLOCKS)
            memcpy(dst + done, block_data(img, (int)b) + bo, chunk);
        else
            memset(dst + done, 0, chunk);
        done += chunk;
    }
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char *img;
    unsigned char *ip;
    const unsigned char *src;
    size_t old_size;
    size_t end;
    size_t done = 0;
    int new_nb;
    int need;
    int ino;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    ino = handle_inode(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (off > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;
    if (len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    end = off + len;
    ip = inode_mut(img, ino);
    old_size = (size_t)load_u32(ip + IN_SIZE);
    new_nb = blocks_for_size(end);
    if (new_nb > FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    need = file_need_blocks(ip, new_nb);
    if (need > free_block_count(img))
        return -FS_ENOSPC;
    if (file_fill_blocks(img, ino, new_nb) != 0)
        return -FS_ENOSPC;

    if (off > old_size)
        file_zero(img, ino, old_size, off - old_size);

    ip = inode_mut(img, ino);
    src = (const unsigned char *)buf;
    while (done < len) {
        size_t pos = off + done;
        size_t bi = pos / (size_t)FS_BLOCK_SIZE;
        size_t bo = pos % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - bo;
        unsigned b;

        if (chunk > len - done)
            chunk = len - done;
        b = ip[IN_BLOCKS + bi];
        if (b < (unsigned)FS_MAX_BLOCKS)
            memcpy(block_data(img, (int)b) + bo, src + done, chunk);
        done += chunk;
    }
    if (end > old_size)
        store_u32(ip + IN_SIZE, (unsigned)end);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img;
    unsigned char *ip;
    size_t old;
    int old_nb;
    int new_nb;
    int need;
    int ino;
    int k;

    if (image == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    ino = handle_inode(img, fd);
    if (ino < 0)
        return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    ip = inode_mut(img, ino);
    old = (size_t)load_u32(ip + IN_SIZE);
    if (size == old)
        return 0;
    old_nb = blocks_for_size(old);
    new_nb = blocks_for_size(size);

    if (size > old) {
        need = file_need_blocks(ip, new_nb);
        if (need > free_block_count(img))
            return -FS_ENOSPC;
        if (file_fill_blocks(img, ino, new_nb) != 0)
            return -FS_ENOSPC;
        file_zero(img, ino, old, size - old);
    } else {
        file_zero(img, ino, size, old - size);
        ip = inode_mut(img, ino);
        for (k = new_nb; k < old_nb; k++) {
            unsigned b = ip[IN_BLOCKS + k];

            if (b < (unsigned)FS_MAX_BLOCKS)
                block_release(img, (int)b);
            ip[IN_BLOCKS + k] = 0xFFu;
        }
    }
    ip = inode_mut(img, ino);
    store_u32(ip + IN_SIZE, (unsigned)size);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    unsigned char *img;
    char comps[MAX_COMP][FS_MAX_NAME + 1];
    int ncomp = 0;
    int parent = 0;
    int final = -1;
    int type;
    int rc;

    if (image == NULL || st == NULL)
        return -FS_EINVAL;
    img = (unsigned char *)image;
    rc = parse_path(path, &ncomp, comps);
    if (rc != 0)
        return rc;
    if (ncomp == 0) {
        st->type = FS_DIR;
        st->size = 0;
        return 0;
    }
    rc = resolve_parent(img, comps, ncomp, &parent, &final);
    if (rc != 0)
        return rc;
    if (final < 0)
        return -FS_ENOENT;
    type = inode_type(img, final);
    st->type = type;
    st->size = (type == FS_FILE) ? inode_size(img, final) : 0;
    return 0;
}

int fs_free_blocks(void *image)
{
    if (image == NULL)
        return -FS_EINVAL;
    return free_block_count((const unsigned char *)image);
}
