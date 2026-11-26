#include "fs.h"

#include <string.h>

/*
 * On-image layout (FS_IMAGE_SIZE bytes):
 *
 *   0..63      superblock
 *   64..3135   inode table: FS_MAX_INODES records of 192 bytes
 *   3136..4095 reserved
 *   4096..8191 data blocks: FS_MAX_BLOCKS blocks of FS_BLOCK_SIZE bytes
 *
 * Superblock:
 *   [0..3]  magic "TFS1"
 *   [4]     layout version (1)
 *   [5]     root inode index (0)
 *   [6..7]  reserved
 *   [8..15] used data-block bitmap (bit set == block in use)
 *
 * Inode record (192 bytes):
 *   [0]      type: 0 free, FS_FILE, FS_DIR
 *   [1]      flags: bit 0 means unlinked but still open (orphan)
 *   [2..3]   size in bytes, little endian
 *   [4..35]  32 data-block indices, 0xFF means no block
 *   [36..137] six directory entries, 17 bytes each:
 *               [0] inode index (0xFF means free)
 *               [1..16] NUL-terminated name
 */

#define SB_MAGIC_OFF        0
#define SB_VERSION_OFF      4
#define SB_ROOT_OFF         5
#define SB_USED_OFF         8

#define INODE_AREA_OFF      64
#define INODE_STRIDE        192

#define INO_TYPE_OFF        0
#define INO_FLAGS_OFF       1
#define INO_SIZE_OFF        2
#define INO_BLOCKS_OFF      4
#define INO_DIRENTS_OFF     36
#define INO_MAX_BLOCKS      FS_MAX_FILE_BLOCKS
#define INO_MAX_DIRENTS     FS_MAX_DIRENTS

#define DIRENT_STRIDE       17
#define DIRENT_INO_OFF      0
#define DIRENT_NAME_OFF     1
#define DIRENT_FREE         0xFF

#define BLOCK_NONE          0xFF
#define FLAG_ORPHAN         0x01

#define DATA_AREA_OFF       4096
#define MAX_PATH_COMPS      (FS_MAX_DEPTH - 1)

typedef struct {
    int active;
    void *image;
    int ino;
} fs_handle;

static fs_handle g_handles[FS_MAX_OPEN];

/* ------------------------------------------------------------------ */
/* Basic image / inode / directory-entry access                        */
/* ------------------------------------------------------------------ */

static unsigned char *img_bytes(void *image)
{
    return (unsigned char *)image;
}

static int image_ok(const void *image)
{
    const unsigned char *p = (const unsigned char *)image;

    return p != NULL &&
           p[SB_MAGIC_OFF + 0] == 'T' &&
           p[SB_MAGIC_OFF + 1] == 'F' &&
           p[SB_MAGIC_OFF + 2] == 'S' &&
           p[SB_MAGIC_OFF + 3] == '1';
}

static unsigned char *inode_at(unsigned char *img, int ino)
{
    return img + INODE_AREA_OFF + (size_t)ino * INODE_STRIDE;
}

static unsigned inode_size(const unsigned char *ip)
{
    return (unsigned)ip[INO_SIZE_OFF] |
           ((unsigned)ip[INO_SIZE_OFF + 1] << 8);
}

static void inode_set_size(unsigned char *ip, unsigned size)
{
    ip[INO_SIZE_OFF] = (unsigned char)(size & 0xFFu);
    ip[INO_SIZE_OFF + 1] = (unsigned char)((size >> 8) & 0xFFu);
}

static int inode_block(const unsigned char *ip, unsigned idx)
{
    return ip[INO_BLOCKS_OFF + idx];
}

static void inode_set_block(unsigned char *ip, unsigned idx, int block)
{
    ip[INO_BLOCKS_OFF + idx] = (unsigned char)block;
}

static unsigned char *dirent_at(unsigned char *ip, int idx)
{
    return ip + INO_DIRENTS_OFF + (size_t)idx * DIRENT_STRIDE;
}

static int dirent_ino(const unsigned char *ip, int idx)
{
    return ip[INO_DIRENTS_OFF + (size_t)idx * DIRENT_STRIDE + DIRENT_INO_OFF];
}

static void dirent_clear(unsigned char *ip, int idx)
{
    unsigned char *d = dirent_at(ip, idx);

    memset(d, 0, DIRENT_STRIDE);
    d[DIRENT_INO_OFF] = DIRENT_FREE;
}

static void dirent_set(unsigned char *ip, int idx, const char *name, int ino)
{
    unsigned char *d = dirent_at(ip, idx);
    size_t len = strlen(name);

    memset(d, 0, DIRENT_STRIDE);
    d[DIRENT_INO_OFF] = (unsigned char)ino;
    memcpy(d + DIRENT_NAME_OFF, name, len);
}

static int dirent_find(const unsigned char *ip, const char *name)
{
    int i;

    for (i = 0; i < INO_MAX_DIRENTS; i++) {
        const unsigned char *d =
            ip + INO_DIRENTS_OFF + (size_t)i * DIRENT_STRIDE;

        if (d[DIRENT_INO_OFF] == DIRENT_FREE) continue;
        if (strcmp((const char *)(d + DIRENT_NAME_OFF), name) == 0) return i;
    }
    return -1;
}

static int dirent_free_slot(const unsigned char *ip)
{
    int i;

    for (i = 0; i < INO_MAX_DIRENTS; i++) {
        if (ip[INO_DIRENTS_OFF + (size_t)i * DIRENT_STRIDE] == DIRENT_FREE)
            return i;
    }
    return -1;
}

static int dir_entry_count(const unsigned char *ip)
{
    int i, n = 0;

    for (i = 0; i < INO_MAX_DIRENTS; i++) {
        if (ip[INO_DIRENTS_OFF + (size_t)i * DIRENT_STRIDE] != DIRENT_FREE)
            n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Block accounting                                                    */
/* ------------------------------------------------------------------ */

static int block_used(const unsigned char *img, int b)
{
    return (img[SB_USED_OFF + (b >> 3)] >> (b & 7)) & 1;
}

static void block_mark(unsigned char *img, int b, int used)
{
    unsigned char mask = (unsigned char)(1u << (b & 7));
    unsigned char *p = img + SB_USED_OFF + (b >> 3);

    if (used)
        *p |= mask;
    else
        *p = (unsigned char)(*p & (unsigned char)~mask);
}

static int count_free_blocks(const unsigned char *img)
{
    int b, n = 0;

    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_used(img, b)) n++;
    }
    return n;
}

static int alloc_block(unsigned char *img)
{
    int b;

    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_used(img, b)) {
            block_mark(img, b, 1);
            return b;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Inode allocation and release                                        */
/* ------------------------------------------------------------------ */

static void inode_init(unsigned char *ip, int type)
{
    int k;

    ip[INO_TYPE_OFF] = (unsigned char)type;
    ip[INO_FLAGS_OFF] = 0;
    inode_set_size(ip, 0);
    for (k = 0; k < INO_MAX_BLOCKS; k++) inode_set_block(ip, (unsigned)k, BLOCK_NONE);
    for (k = 0; k < INO_MAX_DIRENTS; k++) dirent_clear(ip, k);
}

static int alloc_inode(unsigned char *img, int type)
{
    int ino;

    for (ino = 0; ino < FS_MAX_INODES; ino++) {
        unsigned char *ip = inode_at(img, ino);

        if (ip[INO_TYPE_OFF] == 0) {
            inode_init(ip, type);
            return ino;
        }
    }
    return -1;
}

static void release_inode(unsigned char *img, int ino)
{
    unsigned char *ip = inode_at(img, ino);
    int k;

    for (k = 0; k < INO_MAX_BLOCKS; k++) {
        int b = inode_block(ip, (unsigned)k);

        if (b != BLOCK_NONE && b < FS_MAX_BLOCKS) block_mark(img, b, 0);
        inode_set_block(ip, (unsigned)k, BLOCK_NONE);
    }
    for (k = 0; k < INO_MAX_DIRENTS; k++) dirent_clear(ip, k);
    ip[INO_TYPE_OFF] = 0;
    ip[INO_FLAGS_OFF] = 0;
    inode_set_size(ip, 0);
}

/* ------------------------------------------------------------------ */
/* File byte access                                                    */
/* ------------------------------------------------------------------ */

static void file_load(const unsigned char *img, const unsigned char *ip,
                      size_t off, unsigned char *dst, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        size_t pos = off + i;
        unsigned bi = (unsigned)(pos / FS_BLOCK_SIZE);
        unsigned bo = (unsigned)(pos % FS_BLOCK_SIZE);
        int b;

        if (bi >= INO_MAX_BLOCKS) {
            dst[i] = 0;
            continue;
        }
        b = ip[INO_BLOCKS_OFF + bi];
        if (b == BLOCK_NONE || b >= FS_MAX_BLOCKS) {
            dst[i] = 0;
            continue;
        }
        dst[i] = img[DATA_AREA_OFF + (size_t)b * FS_BLOCK_SIZE + bo];
    }
}

static void file_store(unsigned char *img, const unsigned char *ip,
                       size_t off, const unsigned char *src, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        size_t pos = off + i;
        unsigned bi = (unsigned)(pos / FS_BLOCK_SIZE);
        unsigned bo = (unsigned)(pos % FS_BLOCK_SIZE);
        int b;

        if (bi >= INO_MAX_BLOCKS) continue;
        b = ip[INO_BLOCKS_OFF + bi];
        if (b == BLOCK_NONE || b >= FS_MAX_BLOCKS) continue;
        img[DATA_AREA_OFF + (size_t)b * FS_BLOCK_SIZE + bo] = src[i];
    }
}

static void file_zero(unsigned char *img, const unsigned char *ip,
                      size_t from, size_t to)
{
    size_t pos;

    for (pos = from; pos < to; pos++) {
        unsigned bi = (unsigned)(pos / FS_BLOCK_SIZE);
        unsigned bo = (unsigned)(pos % FS_BLOCK_SIZE);
        int b;

        if (bi >= INO_MAX_BLOCKS) continue;
        b = ip[INO_BLOCKS_OFF + bi];
        if (b == BLOCK_NONE || b >= FS_MAX_BLOCKS) continue;
        img[DATA_AREA_OFF + (size_t)b * FS_BLOCK_SIZE + bo] = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Path parsing and lookup                                             */
/* ------------------------------------------------------------------ */

static int parse_path(const char *path, char comps[][FS_MAX_NAME + 1],
                      int *ncomp)
{
    size_t len, i;
    int n = 0;

    if (path == NULL) return -FS_EINVAL;
    len = strlen(path);
    if (len == 0 || path[0] != '/') return -FS_EINVAL;
    if (len > (size_t)FS_MAX_PATH) return -FS_EINVAL;
    if (len == 1) {
        *ncomp = 0;
        return 0;
    }
    if (path[len - 1] == '/') return -FS_EINVAL;

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t clen;
        size_t j;

        while (i < len && path[i] != '/') i++;
        clen = i - start;
        if (clen == 0 || clen > (size_t)FS_MAX_NAME) return -FS_EINVAL;
        if (n >= MAX_PATH_COMPS) return -FS_EINVAL;
        for (j = 0; j < clen; j++) {
            char c = path[start + j];

            if (!((c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == '_' || c == '-'))
                return -FS_EINVAL;
        }
        memcpy(comps[n], path + start, clen);
        comps[n][clen] = '\0';
        n++;
        if (i < len) i++;
    }
    *ncomp = n;
    return 0;
}

static int resolve_dir_path(unsigned char *img,
                            char comps[][FS_MAX_NAME + 1],
                            int ncomp, int *out_ino)
{
    int cur = img[SB_ROOT_OFF];
    int i;

    if (cur >= FS_MAX_INODES) return -FS_EINVAL;
    for (i = 0; i < ncomp; i++) {
        unsigned char *ip = inode_at(img, cur);
        int di, child;
        unsigned char t;

        if (ip[INO_TYPE_OFF] != FS_DIR) return -FS_ENOTDIR;
        di = dirent_find(ip, comps[i]);
        if (di < 0) return -FS_ENOENT;
        child = dirent_ino(ip, di);
        if (child >= FS_MAX_INODES) return -FS_EINVAL;
        t = inode_at(img, child)[INO_TYPE_OFF];
        if (t != FS_FILE && t != FS_DIR) return -FS_ENOENT;
        cur = child;
    }
    if (inode_at(img, cur)[INO_TYPE_OFF] != FS_DIR) return -FS_ENOTDIR;
    *out_ino = cur;
    return 0;
}

static int resolve_child(unsigned char *img, char comps[][FS_MAX_NAME + 1],
                         int ncomp, int *parent_ino, int *dir_index,
                         int *child_ino)
{
    int parent, di, child, rc;
    unsigned char *pip;

    if (ncomp < 1) return -FS_EINVAL;
    rc = resolve_dir_path(img, comps, ncomp - 1, &parent);
    if (rc != 0) return rc;
    pip = inode_at(img, parent);
    di = dirent_find(pip, comps[ncomp - 1]);
    *parent_ino = parent;
    *dir_index = di;
    *child_ino = -1;
    if (di < 0) return 0;
    child = dirent_ino(pip, di);
    if (child >= FS_MAX_INODES) return -FS_EINVAL;
    {
        unsigned char t = inode_at(img, child)[INO_TYPE_OFF];

        if (t != FS_FILE && t != FS_DIR) return -FS_ENOENT;
    }
    *child_ino = child;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Handle table                                                        */
/* ------------------------------------------------------------------ */

static int any_handle_open(void)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (g_handles[i].active) return 1;
    }
    return 0;
}

static int free_handle_slot(void)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (!g_handles[i].active) return i;
    }
    return -1;
}

static fs_handle *handle_at(void *image, int fd)
{
    if (fd < 0 || fd >= FS_MAX_OPEN) return NULL;
    if (!g_handles[fd].active || g_handles[fd].image != image) return NULL;
    return &g_handles[fd];
}

static int inode_has_open_handle(void *image, int ino)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (g_handles[i].active &&
            g_handles[i].image == image &&
            g_handles[i].ino == ino)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Directory-cycle check for rename                                    */
/* ------------------------------------------------------------------ */

static int subtree_contains(unsigned char *img, int from, int target,
                            unsigned char *seen)
{
    unsigned char *ip;
    int i;

    if (from < 0 || from >= FS_MAX_INODES) return 0;
    if (seen[from]) return 0;
    seen[from] = 1;
    if (from == target) return 1;

    ip = inode_at(img, from);
    if (ip[INO_TYPE_OFF] != FS_DIR) return 0;
    for (i = 0; i < INO_MAX_DIRENTS; i++) {
        int child = dirent_ino(ip, i);

        if (child == DIRENT_FREE || child >= FS_MAX_INODES) continue;
        if (subtree_contains(img, child, target, seen)) return 1;
    }
    return 0;
}

static int is_reachable(unsigned char *img, int from, int target)
{
    unsigned char seen[FS_MAX_INODES];

    memset(seen, 0, sizeof seen);
    return subtree_contains(img, from, target, seen);
}

/* ------------------------------------------------------------------ */
/* Node creation                                                       */
/* ------------------------------------------------------------------ */

static int make_node(void *image, const char *path, int type)
{
    unsigned char *img;
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int ncomp, rc, parent, di, child, slot, ino;
    unsigned char *pip;

    if (!image_ok(image) || path == NULL) return -FS_EINVAL;
    rc = parse_path(path, comps, &ncomp);
    if (rc != 0) return rc;
    if (ncomp < 1) return -FS_EINVAL;

    img = img_bytes(image);
    rc = resolve_child(img, comps, ncomp, &parent, &di, &child);
    if (rc != 0) return rc;
    if (di >= 0) return -FS_EEXIST;

    pip = inode_at(img, parent);
    slot = dirent_free_slot(pip);
    if (slot < 0) return -FS_ENOSPC;
    ino = alloc_inode(img, type);
    if (ino < 0) return -FS_ENOSPC;

    dirent_set(pip, slot, comps[ncomp - 1], ino);
    return 0;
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
    unsigned char *img;
    int ino, k;

    if (image == NULL || len != FS_IMAGE_SIZE) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;

    img = img_bytes(image);
    memset(img, 0, FS_IMAGE_SIZE);
    img[SB_MAGIC_OFF + 0] = 'T';
    img[SB_MAGIC_OFF + 1] = 'F';
    img[SB_MAGIC_OFF + 2] = 'S';
    img[SB_MAGIC_OFF + 3] = '1';
    img[SB_VERSION_OFF] = 1;
    img[SB_ROOT_OFF] = 0;

    for (ino = 0; ino < FS_MAX_INODES; ino++) {
        unsigned char *ip = inode_at(img, ino);

        ip[INO_TYPE_OFF] = 0;
        ip[INO_FLAGS_OFF] = 0;
        inode_set_size(ip, 0);
        for (k = 0; k < INO_MAX_BLOCKS; k++)
            inode_set_block(ip, (unsigned)k, BLOCK_NONE);
        for (k = 0; k < INO_MAX_DIRENTS; k++) dirent_clear(ip, k);
    }
    inode_at(img, 0)[INO_TYPE_OFF] = FS_DIR;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    unsigned char *img;
    int root;

    if (image == NULL || len != FS_IMAGE_SIZE) return -FS_EINVAL;
    if (!image_ok(image)) return -FS_EINVAL;
    img = img_bytes(image);
    root = img[SB_ROOT_OFF];
    if (root >= FS_MAX_INODES) return -FS_EINVAL;
    if (inode_at(img, root)[INO_TYPE_OFF] != FS_DIR) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image)
{
    if (!image_ok(image)) return -FS_EINVAL;
    if (any_handle_open()) return -FS_EBUSY;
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
    unsigned char *img, *pip, *tip;
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int ncomp, rc, parent, di, child;

    if (!image_ok(image) || path == NULL) return -FS_EINVAL;
    rc = parse_path(path, comps, &ncomp);
    if (rc != 0) return rc;
    if (ncomp < 1) return -FS_EISDIR;

    img = img_bytes(image);
    rc = resolve_child(img, comps, ncomp, &parent, &di, &child);
    if (rc != 0) return rc;
    if (di < 0) return -FS_ENOENT;

    tip = inode_at(img, child);
    if (tip[INO_TYPE_OFF] == FS_DIR) return -FS_EISDIR;
    if (tip[INO_TYPE_OFF] != FS_FILE) return -FS_ENOENT;

    pip = inode_at(img, parent);
    dirent_clear(pip, di);
    if (inode_has_open_handle(image, child))
        tip[INO_FLAGS_OFF] = (unsigned char)(tip[INO_FLAGS_OFF] | FLAG_ORPHAN);
    else
        release_inode(img, child);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img, *pip, *tip;
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int ncomp, rc, parent, di, child;

    if (!image_ok(image) || path == NULL) return -FS_EINVAL;
    rc = parse_path(path, comps, &ncomp);
    if (rc != 0) return rc;
    if (ncomp < 1) return -FS_EINVAL;

    img = img_bytes(image);
    rc = resolve_child(img, comps, ncomp, &parent, &di, &child);
    if (rc != 0) return rc;
    if (di < 0) return -FS_ENOENT;

    tip = inode_at(img, child);
    if (tip[INO_TYPE_OFF] != FS_DIR) return -FS_ENOTDIR;
    if (dir_entry_count(tip) != 0) return -FS_ENOTEMPTY;

    pip = inode_at(img, parent);
    dirent_clear(pip, di);
    release_inode(img, child);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img, *tip;
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int ncomp, rc, parent, di, child, slot;

    if (!image_ok(image) || path == NULL) return -FS_EINVAL;
    rc = parse_path(path, comps, &ncomp);
    if (rc != 0) return rc;
    if (ncomp < 1) return -FS_EISDIR;

    img = img_bytes(image);
    rc = resolve_child(img, comps, ncomp, &parent, &di, &child);
    if (rc != 0) return rc;
    if (di < 0) return -FS_ENOENT;

    tip = inode_at(img, child);
    if (tip[INO_TYPE_OFF] == FS_DIR) return -FS_EISDIR;
    if (tip[INO_TYPE_OFF] != FS_FILE) return -FS_ENOENT;

    slot = free_handle_slot();
    if (slot < 0) return -FS_EMFILE;
    g_handles[slot].active = 1;
    g_handles[slot].image = image;
    g_handles[slot].ino = child;
    return slot;
}

int fs_close(void *image, int fd)
{
    unsigned char *img, *ip;
    int ino;

    if (!image_ok(image)) return -FS_EINVAL;
    if (fd < 0 || fd >= FS_MAX_OPEN) return -FS_EBADF;
    if (!g_handles[fd].active || g_handles[fd].image != image)
        return -FS_EBADF;

    ino = g_handles[fd].ino;
    g_handles[fd].active = 0;
    g_handles[fd].image = NULL;
    g_handles[fd].ino = -1;

    img = img_bytes(image);
    ip = inode_at(img, ino);
    if (ip[INO_TYPE_OFF] == FS_FILE &&
        (ip[INO_FLAGS_OFF] & FLAG_ORPHAN) &&
        !inode_has_open_handle(image, ino))
        release_inode(img, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    unsigned char *img, *ip;
    fs_handle *h;
    unsigned fsize;
    size_t n;

    if (!image_ok(image)) return -FS_EINVAL;
    h = handle_at(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (len == 0) return 0;

    img = img_bytes(image);
    ip = inode_at(img, h->ino);
    if (ip[INO_TYPE_OFF] != FS_FILE) return -FS_EBADF;

    fsize = inode_size(ip);
    if (off >= (size_t)fsize) return 0;
    n = (size_t)fsize - off;
    if (n > len) n = len;
    if (buf == NULL) return -FS_EINVAL;

    file_load(img, ip, off, (unsigned char *)buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char *img, *ip;
    fs_handle *h;
    unsigned old_size, new_size, old_bc, new_bc, need, k;
    size_t new_end;

    if (!image_ok(image)) return -FS_EINVAL;
    h = handle_at(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (len > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;
    if (off > (size_t)FS_MAX_FILE_BYTES - len) return -FS_EFBIG;

    img = img_bytes(image);
    ip = inode_at(img, h->ino);
    if (ip[INO_TYPE_OFF] != FS_FILE) return -FS_EBADF;

    old_size = inode_size(ip);
    new_end = off + len;
    new_size = (new_end > (size_t)old_size) ? (unsigned)new_end : old_size;
    old_bc = (old_size + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE;
    new_bc = (new_size + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE;
    need = new_bc - old_bc;

    if ((int)need > count_free_blocks(img)) return -FS_ENOSPC;

    for (k = old_bc; k < new_bc; k++) {
        int b = alloc_block(img);

        inode_set_block(ip, k, b);
        memset(img + DATA_AREA_OFF + (size_t)b * FS_BLOCK_SIZE, 0,
               FS_BLOCK_SIZE);
    }
    if (off > (size_t)old_size)
        file_zero(img, ip, (size_t)old_size, off);
    file_store(img, ip, off, (const unsigned char *)buf, len);
    inode_set_size(ip, new_size);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img, *ip;
    fs_handle *h;
    unsigned old_size, old_bc, new_bc, need, k;

    if (!image_ok(image)) return -FS_EINVAL;
    h = handle_at(image, fd);
    if (h == NULL) return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;

    img = img_bytes(image);
    ip = inode_at(img, h->ino);
    if (ip[INO_TYPE_OFF] != FS_FILE) return -FS_EBADF;

    old_size = inode_size(ip);
    if ((size_t)old_size == size) return 0;
    old_bc = (old_size + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE;
    new_bc = ((unsigned)size + FS_BLOCK_SIZE - 1u) / FS_BLOCK_SIZE;

    if (size > (size_t)old_size) {
        need = new_bc - old_bc;
        if ((int)need > count_free_blocks(img)) return -FS_ENOSPC;
        for (k = old_bc; k < new_bc; k++) {
            int b = alloc_block(img);

            inode_set_block(ip, k, b);
            memset(img + DATA_AREA_OFF + (size_t)b * FS_BLOCK_SIZE, 0,
                   FS_BLOCK_SIZE);
        }
        file_zero(img, ip, (size_t)old_size, size);
    } else {
        for (k = new_bc; k < old_bc; k++) {
            int b = inode_block(ip, k);

            if (b != BLOCK_NONE && b < FS_MAX_BLOCKS) block_mark(img, b, 0);
            inode_set_block(ip, k, BLOCK_NONE);
        }
    }
    inode_set_size(ip, (unsigned)size);
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    unsigned char *img, *oip, *nip;
    char oc[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    char nc[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int on, nn, rc;
    int op, odi, oino, np, ndi, nino, slot;

    if (!image_ok(image) || oldpath == NULL || newpath == NULL)
        return -FS_EINVAL;
    rc = parse_path(oldpath, oc, &on);
    if (rc != 0) return rc;
    rc = parse_path(newpath, nc, &nn);
    if (rc != 0) return rc;
    if (on < 1 || nn < 1) return -FS_EINVAL;

    img = img_bytes(image);
    rc = resolve_child(img, oc, on, &op, &odi, &oino);
    if (rc != 0) return rc;
    if (odi < 0) return -FS_ENOENT;
    rc = resolve_child(img, nc, nn, &np, &ndi, &nino);
    if (rc != 0) return rc;

    oip = inode_at(img, oino);
    if (oip[INO_TYPE_OFF] == FS_DIR && is_reachable(img, oino, np))
        return -FS_EINVAL;

    if (ndi >= 0) {
        if (nino == oino) return 0;
        return -FS_EEXIST;
    }

    nip = inode_at(img, np);
    if (op == np) {
        slot = odi;
    } else {
        if (dir_entry_count(nip) >= FS_MAX_DIRENTS) return -FS_ENOSPC;
        slot = dirent_free_slot(nip);
        if (slot < 0) return -FS_ENOSPC;
    }

    dirent_clear(inode_at(img, op), odi);
    dirent_set(nip, slot, nc[nn - 1], oino);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    unsigned char *img, *ip;
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int ncomp, rc, parent, di, child;

    if (!image_ok(image) || path == NULL || st == NULL) return -FS_EINVAL;
    rc = parse_path(path, comps, &ncomp);
    if (rc != 0) return rc;

    img = img_bytes(image);
    if (ncomp == 0) {
        st->type = FS_DIR;
        st->size = 0;
        return 0;
    }

    rc = resolve_child(img, comps, ncomp, &parent, &di, &child);
    if (rc != 0) return rc;
    if (di < 0) return -FS_ENOENT;

    ip = inode_at(img, child);
    if (ip[INO_TYPE_OFF] == FS_DIR) {
        st->type = FS_DIR;
        st->size = 0;
    } else {
        st->type = FS_FILE;
        st->size = inode_size(ip);
    }
    return 0;
}

int fs_free_blocks(void *image)
{
    if (!image_ok(image)) return -FS_EINVAL;
    return count_free_blocks((const unsigned char *)image);
}
