/*
 * Tiny deterministic in-memory file system.
 *
 * Image layout (FS_IMAGE_SIZE = 8192 bytes):
 *   0..3      magic
 *   4..11     block bitmap (64 bits, bit set = block in use)
 *   12..31    reserved
 *   32..2847  inode table (16 inodes x 176 bytes)
 *   4096..8191 data blocks (64 blocks x 64 bytes)
 */

#include "fs.h"

#include <string.h>

#define FS_MAGIC 0x46534D31u

#define IMG_MAGIC_OFF    0
#define IMG_BITMAP_OFF   4
#define IMG_INODE_OFF    32
#define IMG_DATA_OFF     4096

#define INODE_SIZE       176
#define INODE_TYPE_OFF   0
#define INODE_FLAGS_OFF  1
#define INODE_SIZE_OFF   2
#define INODE_BLOCK_OFF  4
#define INODE_DIRENT_OFF 68

#define DIRENT_SIZE      18
#define DIRENT_USED_OFF  0
#define DIRENT_INO_OFF   1
#define DIRENT_NAME_OFF  2
#define DIRENT_NAME_MAX  16

#define NO_BLOCK         0xFFFFu
#define FLAG_DELETED     0x01u

#define MAX_PATH_COMPS   (FS_MAX_DEPTH - 1)

_Static_assert(IMG_INODE_OFF + FS_MAX_INODES * INODE_SIZE <= IMG_DATA_OFF,
               "inode table overlaps data area");
_Static_assert(IMG_DATA_OFF + FS_MAX_BLOCKS * FS_BLOCK_SIZE == FS_IMAGE_SIZE,
               "data area does not fill the image");
_Static_assert(INODE_BLOCK_OFF + 2 * FS_MAX_FILE_BLOCKS <= INODE_DIRENT_OFF,
               "block table overlaps dirents");
_Static_assert(INODE_DIRENT_OFF + FS_MAX_DIRENTS * DIRENT_SIZE == INODE_SIZE,
               "inode size mismatch");
_Static_assert(DIRENT_NAME_MAX >= FS_MAX_NAME + 1,
               "dirent name field too small");

typedef struct {
    int used;
    void *image;
    int ino;
} fs_handle;

static fs_handle fs_handles[FS_MAX_OPEN];

typedef struct {
    int n;
    char comp[MAX_PATH_COMPS][FS_MAX_NAME + 1];
} fs_path;

/* ------------------------------------------------------------------ */
/* Little-endian field helpers (unaligned-safe byte access).          */
/* ------------------------------------------------------------------ */

static unsigned fs_get16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static void fs_put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static unsigned fs_get32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) |
           ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static void fs_put32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static int fs_name_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

static size_t fs_dirent_name_len(const unsigned char *name)
{
    size_t n = 0;
    while (n < FS_MAX_NAME && name[n] != 0)
        n++;
    return n;
}

/* ------------------------------------------------------------------ */
/* Basic image accessors.                                             */
/* ------------------------------------------------------------------ */

static int fs_valid(const unsigned char *img)
{
    return fs_get32(img + IMG_MAGIC_OFF) == FS_MAGIC;
}

static int fs_bit(const unsigned char *img, int b)
{
    return (img[IMG_BITMAP_OFF + (b >> 3)] >> (b & 7)) & 1;
}

static void fs_bit_set(unsigned char *img, int b)
{
    img[IMG_BITMAP_OFF + (b >> 3)] |= (unsigned char)(1u << (b & 7));
}

static void fs_bit_clear(unsigned char *img, int b)
{
    img[IMG_BITMAP_OFF + (b >> 3)] &= (unsigned char)~(1u << (b & 7));
}

static int fs_count_free(const unsigned char *img)
{
    int n = 0;
    int i;

    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (!fs_bit(img, i))
            n++;
    }
    return n;
}

static int fs_block_alloc(unsigned char *img)
{
    int i;

    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (!fs_bit(img, i)) {
            fs_bit_set(img, i);
            memset(img + IMG_DATA_OFF + (size_t)i * FS_BLOCK_SIZE, 0,
                   FS_BLOCK_SIZE);
            return i;
        }
    }
    return -1;
}

static unsigned char *fs_inode(unsigned char *img, int ino)
{
    return img + IMG_INODE_OFF + (size_t)ino * INODE_SIZE;
}

static const unsigned char *fs_inode_c(const unsigned char *img, int ino)
{
    return img + IMG_INODE_OFF + (size_t)ino * INODE_SIZE;
}

static void fs_inode_clear(unsigned char *ip)
{
    int i;

    memset(ip, 0, INODE_SIZE);
    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++)
        fs_put16(ip + INODE_BLOCK_OFF + (size_t)i * 2, NO_BLOCK);
}

static void fs_inode_release(unsigned char *img, int ino)
{
    unsigned char *ip = fs_inode(img, ino);
    int i;

    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++) {
        unsigned b = fs_get16(ip + INODE_BLOCK_OFF + (size_t)i * 2);
        if (b < FS_MAX_BLOCKS)
            fs_bit_clear(img, (int)b);
    }
    fs_inode_clear(ip);
}

static int fs_inode_block_count(const unsigned char *ip)
{
    int n = 0;
    int i;

    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++) {
        if (fs_get16(ip + INODE_BLOCK_OFF + (size_t)i * 2) != NO_BLOCK)
            n++;
    }
    return n;
}

static int fs_inode_find_free(const unsigned char *img)
{
    int i;

    for (i = 1; i < FS_MAX_INODES; i++) {
        if (fs_inode_c(img, i)[INODE_TYPE_OFF] == 0)
            return i;
    }
    return -1;
}

static void fs_inode_grow(unsigned char *img, unsigned char *ip, int needed)
{
    int cur = fs_inode_block_count(ip);
    int i;

    for (i = cur; i < needed; i++) {
        int b = fs_block_alloc(img);
        if (b < 0)
            return;
        fs_put16(ip + INODE_BLOCK_OFF + (size_t)i * 2, (unsigned)b);
    }
}

/* ------------------------------------------------------------------ */
/* Directory entries.                                                 */
/* ------------------------------------------------------------------ */

static unsigned char *fs_dirent(unsigned char *ip, int idx)
{
    return ip + INODE_DIRENT_OFF + (size_t)idx * DIRENT_SIZE;
}

static const unsigned char *fs_dirent_c(const unsigned char *ip, int idx)
{
    return ip + INODE_DIRENT_OFF + (size_t)idx * DIRENT_SIZE;
}

static int fs_dir_find_idx(const unsigned char *ip, const char *name,
                           size_t nlen)
{
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        const unsigned char *e = fs_dirent_c(ip, i);
        const unsigned char *en;

        if (e[DIRENT_USED_OFF] == 0)
            continue;
        en = e + DIRENT_NAME_OFF;
        if (fs_dirent_name_len(en) == nlen &&
            memcmp(en, name, nlen) == 0)
            return i;
    }
    return -1;
}

static int fs_dir_find_ino(const unsigned char *ip, const char *name,
                           size_t nlen)
{
    int idx = fs_dir_find_idx(ip, name, nlen);

    if (idx < 0)
        return -1;
    return (int)fs_dirent_c(ip, idx)[DIRENT_INO_OFF];
}

static int fs_dir_free_slot(const unsigned char *ip)
{
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (fs_dirent_c(ip, i)[DIRENT_USED_OFF] == 0)
            return i;
    }
    return -1;
}

static void fs_dir_add(unsigned char *ip, int ino, const char *name,
                       size_t nlen)
{
    int idx = fs_dir_free_slot(ip);
    unsigned char *e;

    if (idx < 0)
        return;
    e = fs_dirent(ip, idx);
    e[DIRENT_USED_OFF] = 1;
    e[DIRENT_INO_OFF] = (unsigned char)ino;
    memset(e + DIRENT_NAME_OFF, 0, DIRENT_NAME_MAX);
    memcpy(e + DIRENT_NAME_OFF, name, nlen);
}

static void fs_dir_remove(unsigned char *ip, int idx)
{
    memset(fs_dirent(ip, idx), 0, DIRENT_SIZE);
}

static int fs_dir_empty(const unsigned char *ip)
{
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (fs_dirent_c(ip, i)[DIRENT_USED_OFF])
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* File data access (block mapped, holes read as zero).               */
/* ------------------------------------------------------------------ */

static void fs_data_zero(unsigned char *img, const unsigned char *ip,
                         size_t from, size_t to)
{
    size_t pos = from;

    while (pos < to) {
        int bi = (int)(pos / FS_BLOCK_SIZE);
        size_t bo = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        unsigned b;

        if (chunk > to - pos)
            chunk = to - pos;
        b = fs_get16(ip + INODE_BLOCK_OFF + (size_t)bi * 2);
        if (b < FS_MAX_BLOCKS)
            memset(img + IMG_DATA_OFF + (size_t)b * FS_BLOCK_SIZE + bo, 0,
                   chunk);
        pos += chunk;
    }
}

static void fs_data_read(const unsigned char *img, const unsigned char *ip,
                         size_t pos, unsigned char *dst, size_t n)
{
    size_t done = 0;

    while (done < n) {
        size_t p = pos + done;
        int bi = (int)(p / FS_BLOCK_SIZE);
        size_t bo = p % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        unsigned b;

        if (chunk > n - done)
            chunk = n - done;
        b = fs_get16(ip + INODE_BLOCK_OFF + (size_t)bi * 2);
        if (b < FS_MAX_BLOCKS)
            memcpy(dst + done,
                   img + IMG_DATA_OFF + (size_t)b * FS_BLOCK_SIZE + bo,
                   chunk);
        else
            memset(dst + done, 0, chunk);
        done += chunk;
    }
}

static void fs_data_write(unsigned char *img, const unsigned char *ip,
                          size_t pos, const unsigned char *src, size_t n)
{
    size_t done = 0;

    while (done < n) {
        size_t p = pos + done;
        int bi = (int)(p / FS_BLOCK_SIZE);
        size_t bo = p % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        unsigned b;

        if (chunk > n - done)
            chunk = n - done;
        b = fs_get16(ip + INODE_BLOCK_OFF + (size_t)bi * 2);
        if (b < FS_MAX_BLOCKS) {
            memcpy(img + IMG_DATA_OFF + (size_t)b * FS_BLOCK_SIZE + bo,
                   src + done, chunk);
        }
        done += chunk;
    }
}

/* ------------------------------------------------------------------ */
/* Path parsing and lookup.                                           */
/* ------------------------------------------------------------------ */

static int fs_parse_path(const char *path, fs_path *p)
{
    size_t len;
    size_t i;

    if (path == NULL)
        return -FS_EINVAL;
    len = strlen(path);
    if (len == 0 || len > FS_MAX_PATH)
        return -FS_EINVAL;
    if (path[0] != '/')
        return -FS_EINVAL;

    p->n = 0;
    if (len == 1)
        return 0;

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t clen;
        size_t j;

        while (i < len && path[i] != '/')
            i++;
        clen = i - start;
        if (clen == 0 || clen > FS_MAX_NAME)
            return -FS_EINVAL;
        for (j = 0; j < clen; j++) {
            if (!fs_name_char((unsigned char)path[start + j]))
                return -FS_EINVAL;
        }
        if (p->n >= MAX_PATH_COMPS)
            return -FS_EINVAL;
        memcpy(p->comp[p->n], path + start, clen);
        p->comp[p->n][clen] = '\0';
        p->n++;

        if (i == len)
            break;
        i++;
        if (i == len)
            return -FS_EINVAL;
    }
    return 0;
}

static int fs_lookup(const unsigned char *img, const fs_path *p, int *out)
{
    int cur = 0;
    int k;

    for (k = 0; k < p->n; k++) {
        const unsigned char *ip = fs_inode_c(img, cur);
        int ino;

        if (ip[INODE_TYPE_OFF] != FS_DIR)
            return -FS_ENOTDIR;
        ino = fs_dir_find_ino(ip, p->comp[k], strlen(p->comp[k]));
        if (ino < 0)
            return -FS_ENOENT;
        if (ino >= FS_MAX_INODES)
            return -FS_EINVAL;
        cur = ino;
    }
    *out = cur;
    return 0;
}

/* Resolve everything except the final component; the parent must be a
 * directory.  Paths with no final component ("/") are rejected. */
static int fs_lookup_parent(const unsigned char *img, const fs_path *p,
                            int *parent)
{
    int cur = 0;
    int k;

    if (p->n == 0)
        return -FS_EINVAL;

    for (k = 0; k < p->n - 1; k++) {
        const unsigned char *ip = fs_inode_c(img, cur);
        int ino;

        if (ip[INODE_TYPE_OFF] != FS_DIR)
            return -FS_ENOTDIR;
        ino = fs_dir_find_ino(ip, p->comp[k], strlen(p->comp[k]));
        if (ino < 0)
            return -FS_ENOENT;
        if (ino >= FS_MAX_INODES)
            return -FS_EINVAL;
        cur = ino;
    }

    if (fs_inode_c(img, cur)[INODE_TYPE_OFF] != FS_DIR)
        return -FS_ENOTDIR;
    *parent = cur;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Handle table helpers.                                              */
/* ------------------------------------------------------------------ */

static int fs_handle_ino(void *image, int fd, int *ino)
{
    if (fd < 0 || fd >= FS_MAX_OPEN)
        return -FS_EBADF;
    if (!fs_handles[fd].used)
        return -FS_EBADF;
    if (fs_handles[fd].image != image)
        return -FS_EBADF;
    if (fs_handles[fd].ino < 0 || fs_handles[fd].ino >= FS_MAX_INODES)
        return -FS_EBADF;
    *ino = fs_handles[fd].ino;
    return 0;
}

static int fs_any_handle(void)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (fs_handles[i].used)
            return 1;
    }
    return 0;
}

static int fs_handles_on(const void *image, int ino)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (fs_handles[i].used && fs_handles[i].image == image &&
            fs_handles[i].ino == ino)
            return 1;
    }
    return 0;
}

static int fs_handles_on_image(const void *image)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (fs_handles[i].used && fs_handles[i].image == image)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Tree helpers used by rename.                                       */
/* ------------------------------------------------------------------ */

static int fs_subtree_contains(const unsigned char *img, int root, int target)
{
    const unsigned char *ip;
    int i;

    if (root == target)
        return 1;
    ip = fs_inode_c(img, root);
    if (ip[INODE_TYPE_OFF] != FS_DIR)
        return 0;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        const unsigned char *e = fs_dirent_c(ip, i);
        int child;

        if (!e[DIRENT_USED_OFF])
            continue;
        child = (int)e[DIRENT_INO_OFF];
        if (child > 0 && child < FS_MAX_INODES &&
            fs_subtree_contains(img, child, target))
            return 1;
    }
    return 0;
}

static int fs_dir_height(const unsigned char *img, int ino)
{
    const unsigned char *ip = fs_inode_c(img, ino);
    int best = 0;
    int i;

    if (ip[INODE_TYPE_OFF] != FS_DIR)
        return 0;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        const unsigned char *e = fs_dirent_c(ip, i);
        int child;
        int h;

        if (!e[DIRENT_USED_OFF])
            continue;
        child = (int)e[DIRENT_INO_OFF];
        if (child <= 0 || child >= FS_MAX_INODES)
            continue;
        if (fs_inode_c(img, child)[INODE_TYPE_OFF] == FS_DIR) {
            h = 1 + fs_dir_height(img, child);
            if (h > best)
                best = h;
        }
    }
    return best;
}

/* ------------------------------------------------------------------ */
/* Public API.                                                        */
/* ------------------------------------------------------------------ */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    unsigned char *img = (unsigned char *)image;
    int i;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (fs_handles_on_image(image))
        return -FS_EBUSY;

    memset(img, 0, FS_IMAGE_SIZE);
    fs_put32(img + IMG_MAGIC_OFF, FS_MAGIC);
    for (i = 0; i < FS_MAX_INODES; i++)
        fs_inode_clear(fs_inode(img, i));
    fs_inode(img, 0)[INODE_TYPE_OFF] = FS_DIR;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (!fs_valid((const unsigned char *)image))
        return -FS_EINVAL;
    if (fs_any_handle())
        return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image)
{
    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid((const unsigned char *)image))
        return -FS_EINVAL;
    if (fs_any_handle())
        return -FS_EBUSY;
    return 0;
}

static int fs_make_node(void *image, const char *path, int type)
{
    unsigned char *img = (unsigned char *)image;
    fs_path p;
    int parent;
    const char *leaf;
    size_t llen;
    unsigned char *pip;
    unsigned char *ip;
    int ino;
    int rc;

    rc = fs_parse_path(path, &p);
    if (rc)
        return rc;
    rc = fs_lookup_parent(img, &p, &parent);
    if (rc)
        return rc;

    leaf = p.comp[p.n - 1];
    llen = strlen(leaf);
    pip = fs_inode(img, parent);

    if (fs_dir_find_idx(pip, leaf, llen) >= 0)
        return -FS_EEXIST;
    if (fs_dir_free_slot(pip) < 0)
        return -FS_ENOSPC;
    ino = fs_inode_find_free(img);
    if (ino < 0)
        return -FS_ENOSPC;

    ip = fs_inode(img, ino);
    fs_inode_clear(ip);
    ip[INODE_TYPE_OFF] = (unsigned char)type;
    fs_dir_add(pip, ino, leaf, llen);
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid((const unsigned char *)image))
        return -FS_EINVAL;
    return fs_make_node(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid((const unsigned char *)image))
        return -FS_EINVAL;
    return fs_make_node(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    fs_path p;
    int parent;
    const char *leaf;
    size_t llen;
    unsigned char *pip;
    unsigned char *e;
    unsigned char *ip;
    int idx;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_parse_path(path, &p);
    if (rc)
        return rc;
    rc = fs_lookup_parent(img, &p, &parent);
    if (rc)
        return rc;

    leaf = p.comp[p.n - 1];
    llen = strlen(leaf);
    pip = fs_inode(img, parent);
    idx = fs_dir_find_idx(pip, leaf, llen);
    if (idx < 0)
        return -FS_ENOENT;

    e = fs_dirent(pip, idx);
    ino = (int)e[DIRENT_INO_OFF];
    if (ino < 0 || ino >= FS_MAX_INODES)
        return -FS_EINVAL;
    ip = fs_inode(img, ino);
    if (ip[INODE_TYPE_OFF] == FS_DIR)
        return -FS_EISDIR;

    fs_dir_remove(pip, idx);
    if (ip[INODE_TYPE_OFF] == 0)
        return 0;
    if (fs_handles_on(image, ino))
        ip[INODE_FLAGS_OFF] |= FLAG_DELETED;
    else
        fs_inode_release(img, ino);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    fs_path p;
    int parent;
    const char *leaf;
    size_t llen;
    unsigned char *pip;
    unsigned char *ip;
    int idx;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_parse_path(path, &p);
    if (rc)
        return rc;
    rc = fs_lookup_parent(img, &p, &parent);
    if (rc)
        return rc;

    leaf = p.comp[p.n - 1];
    llen = strlen(leaf);
    pip = fs_inode(img, parent);
    idx = fs_dir_find_idx(pip, leaf, llen);
    if (idx < 0)
        return -FS_ENOENT;

    ino = (int)fs_dirent(pip, idx)[DIRENT_INO_OFF];
    if (ino < 0 || ino >= FS_MAX_INODES)
        return -FS_EINVAL;
    ip = fs_inode(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_DIR)
        return -FS_ENOTDIR;
    if (!fs_dir_empty(ip))
        return -FS_ENOTEMPTY;

    fs_dir_remove(pip, idx);
    fs_inode_release(img, ino);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    fs_path p;
    const unsigned char *ip;
    int ino;
    int fd;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_parse_path(path, &p);
    if (rc)
        return rc;
    rc = fs_lookup(img, &p, &ino);
    if (rc)
        return rc;

    ip = fs_inode_c(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_FILE)
        return -FS_EISDIR;

    fd = -1;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (!fs_handles[i].used) {
            fd = i;
            break;
        }
    }
    if (fd < 0)
        return -FS_EMFILE;

    fs_handles[fd].used = 1;
    fs_handles[fd].image = image;
    fs_handles[fd].ino = ino;
    return fd;
}

int fs_close(void *image, int fd)
{
    unsigned char *img = (unsigned char *)image;
    unsigned char *ip;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_handle_ino(image, fd, &ino);
    if (rc)
        return rc;

    fs_handles[fd].used = 0;
    fs_handles[fd].image = NULL;
    fs_handles[fd].ino = -1;

    ip = fs_inode(img, ino);
    if (ip[INODE_TYPE_OFF] != 0 && (ip[INODE_FLAGS_OFF] & FLAG_DELETED)) {
        if (!fs_handles_on(image, ino))
            fs_inode_release(img, ino);
    }
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    const unsigned char *img = (const unsigned char *)image;
    const unsigned char *ip;
    size_t size;
    size_t n;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_handle_ino(image, fd, &ino);
    if (rc)
        return rc;

    ip = fs_inode_c(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_FILE)
        return -FS_EBADF;

    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;

    size = (size_t)fs_get16(ip + INODE_SIZE_OFF);
    if (off >= size)
        return 0;

    n = size - off;
    if (n > len)
        n = len;
    fs_data_read(img, ip, off, (unsigned char *)buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    unsigned char *ip;
    size_t end;
    size_t old;
    int needed;
    int cur;
    int ino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_handle_ino(image, fd, &ino);
    if (rc)
        return rc;

    ip = fs_inode(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_FILE)
        return -FS_EBADF;

    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (len > FS_MAX_FILE_BYTES || off > FS_MAX_FILE_BYTES - len)
        return -FS_EFBIG;

    end = off + len;
    needed = (int)((end + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
    cur = fs_inode_block_count(ip);
    if (needed > cur) {
        if (fs_count_free(img) < needed - cur)
            return -FS_ENOSPC;
    }

    old = (size_t)fs_get16(ip + INODE_SIZE_OFF);
    if (needed > cur)
        fs_inode_grow(img, ip, needed);
    if (end > old) {
        fs_data_zero(img, ip, old, end);
        fs_put16(ip + INODE_SIZE_OFF, (unsigned)end);
    }
    fs_data_write(img, ip, off, (const unsigned char *)buf, len);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img = (unsigned char *)image;
    unsigned char *ip;
    size_t old;
    int needed;
    int cur;
    int ino;
    int i;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_handle_ino(image, fd, &ino);
    if (rc)
        return rc;

    ip = fs_inode(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_FILE)
        return -FS_EBADF;

    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    needed = (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
    cur = fs_inode_block_count(ip);
    old = (size_t)fs_get16(ip + INODE_SIZE_OFF);

    if (needed > cur) {
        if (fs_count_free(img) < needed - cur)
            return -FS_ENOSPC;
    }

    if (size > old) {
        if (needed > cur)
            fs_inode_grow(img, ip, needed);
        fs_data_zero(img, ip, old, size);
    } else if (size < old) {
        for (i = needed; i < cur; i++) {
            unsigned b = fs_get16(ip + INODE_BLOCK_OFF + (size_t)i * 2);
            if (b < FS_MAX_BLOCKS)
                fs_bit_clear(img, (int)b);
            fs_put16(ip + INODE_BLOCK_OFF + (size_t)i * 2, NO_BLOCK);
        }
        if (size % FS_BLOCK_SIZE != 0 && needed > 0) {
            unsigned b = fs_get16(ip + INODE_BLOCK_OFF +
                                  (size_t)(needed - 1) * 2);
            if (b < FS_MAX_BLOCKS) {
                size_t bo = size % FS_BLOCK_SIZE;
                memset(img + IMG_DATA_OFF + (size_t)b * FS_BLOCK_SIZE + bo,
                       0, FS_BLOCK_SIZE - bo);
            }
        }
    }

    fs_put16(ip + INODE_SIZE_OFF, (unsigned)size);
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    unsigned char *img = (unsigned char *)image;
    fs_path po;
    fs_path pn;
    const char *oleaf;
    const char *nleaf;
    size_t olen;
    size_t nlen;
    unsigned char *oip;
    int opar;
    int npar;
    int oidx;
    int oino;
    int rc;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_parse_path(oldpath, &po);
    if (rc)
        return rc;
    rc = fs_parse_path(newpath, &pn);
    if (rc)
        return rc;
    if (po.n == 0 || pn.n == 0)
        return -FS_EINVAL;

    rc = fs_lookup_parent(img, &po, &opar);
    if (rc)
        return rc;
    oleaf = po.comp[po.n - 1];
    olen = strlen(oleaf);
    oidx = fs_dir_find_idx(fs_inode_c(img, opar), oleaf, olen);
    if (oidx < 0)
        return -FS_ENOENT;
    oino = (int)fs_dirent_c(fs_inode_c(img, opar), oidx)[DIRENT_INO_OFF];
    if (oino < 0 || oino >= FS_MAX_INODES)
        return -FS_EINVAL;
    oip = fs_inode(img, oino);
    if (oip[INODE_TYPE_OFF] == 0)
        return -FS_ENOENT;

    rc = fs_lookup_parent(img, &pn, &npar);
    if (rc)
        return rc;
    nleaf = pn.comp[pn.n - 1];
    nlen = strlen(nleaf);

    if (opar == npar && olen == nlen && memcmp(oleaf, nleaf, olen) == 0)
        return 0;

    if (fs_dir_find_idx(fs_inode_c(img, npar), nleaf, nlen) >= 0)
        return -FS_EEXIST;

    if (oip[INODE_TYPE_OFF] == FS_DIR) {
        if (fs_subtree_contains(img, oino, npar))
            return -FS_EINVAL;
        if (pn.n + 1 + fs_dir_height(img, oino) > FS_MAX_DEPTH)
            return -FS_EINVAL;
    }

    if (opar != npar && fs_dir_free_slot(fs_inode_c(img, npar)) < 0)
        return -FS_ENOSPC;

    fs_dir_remove(fs_inode(img, opar), oidx);
    fs_dir_add(fs_inode(img, npar), oino, nleaf, nlen);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    const unsigned char *img = (const unsigned char *)image;
    const unsigned char *ip;
    fs_path p;
    int ino;
    int rc;

    if (image == NULL || st == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;

    rc = fs_parse_path(path, &p);
    if (rc)
        return rc;
    rc = fs_lookup(img, &p, &ino);
    if (rc)
        return rc;

    ip = fs_inode_c(img, ino);
    if (ip[INODE_TYPE_OFF] != FS_FILE && ip[INODE_TYPE_OFF] != FS_DIR)
        return -FS_ENOENT;

    st->type = (int)ip[INODE_TYPE_OFF];
    st->size = (ip[INODE_TYPE_OFF] == FS_FILE)
                   ? (size_t)fs_get16(ip + INODE_SIZE_OFF)
                   : 0;
    return 0;
}

int fs_free_blocks(void *image)
{
    const unsigned char *img = (const unsigned char *)image;

    if (image == NULL)
        return -FS_EINVAL;
    if (!fs_valid(img))
        return -FS_EINVAL;
    return fs_count_free(img);
}
