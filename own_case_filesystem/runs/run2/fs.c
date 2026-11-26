/*
 * Tiny in-memory file system.
 *
 * Image layout (all integers little-endian, written byte by byte):
 *   offset 0      superblock: magic at 0, 64-bit block bitmap at 8
 *   offset 64     inode table: FS_MAX_INODES records of 160 bytes
 *   offset 4096   data region: FS_MAX_BLOCKS blocks of FS_BLOCK_SIZE bytes
 *
 * An inode record holds:
 *   0   type (0 free, FS_FILE, FS_DIR)
 *   1   named flag (cleared when the name is unlinked but handles remain)
 *   4   byte size
 *   8   32 block pointers (one per file block)
 *   40  FS_MAX_DIRENTS directory entries of 18 bytes (16-byte name + child)
 *
 * Directories use no data blocks; their entries live inside the inode record.
 * Open handles are session state: a static slot table whose handles encode a
 * monotonically increasing generation, so a closed handle value never becomes
 * valid again.  An unlinked inode survives until its last handle is closed.
 */
#include "fs.h"

#include <string.h>

#define FS_MAGIC 0x31444653u

#define SB_MAGIC_OFF  0u
#define SB_BITMAP_OFF 8u

#define INODE_BASE   64u
#define INODE_REC    160u
#define INO_TYPE_OFF 0u
#define INO_LINK_OFF 1u
#define INO_SIZE_OFF 4u
#define INO_BLKS_OFF 8u
#define INO_ENT_OFF  40u

#define ENT_REC       18u
#define ENT_NAME_OFF  0u
#define ENT_NAME_CAP  16u
#define ENT_CHILD_OFF 16u

#define DATA_BASE  4096u
#define DATA_BYTES ((size_t)FS_MAX_BLOCKS * (size_t)FS_BLOCK_SIZE)

_Static_assert(INODE_BASE + (size_t)FS_MAX_INODES * INODE_REC <= DATA_BASE,
               "inode table overlaps data region");
_Static_assert(DATA_BASE + DATA_BYTES <= (size_t)FS_IMAGE_SIZE,
               "data region exceeds image");
_Static_assert(INO_BLKS_OFF + (size_t)FS_MAX_FILE_BLOCKS <= INO_ENT_OFF,
               "block pointers overlap directory entries");
_Static_assert(INO_ENT_OFF + (size_t)FS_MAX_DIRENTS * ENT_REC <= INODE_REC,
               "directory entries exceed inode record");

typedef struct {
    int used;
    int ino;
    unsigned gen;
} handle_slot;

typedef struct {
    int ncomp;
    char name[FS_MAX_DEPTH][FS_MAX_NAME + 1];
} parsed_path;

static handle_slot g_slots[FS_MAX_OPEN];
static unsigned g_next_gen = 1u;
static int g_nopen = 0;

/* ------------------------------------------------------------------ bytes */

static unsigned rd8(const unsigned char *p, size_t off) {
    return (unsigned)p[off];
}

static void wr8(unsigned char *p, size_t off, unsigned v) {
    p[off] = (unsigned char)(v & 0xffu);
}

static unsigned rd32(const unsigned char *p, size_t off) {
    return (unsigned)p[off] |
           ((unsigned)p[off + 1] << 8) |
           ((unsigned)p[off + 2] << 16) |
           ((unsigned)p[off + 3] << 24);
}

static void wr32(unsigned char *p, size_t off, unsigned v) {
    p[off] = (unsigned char)(v & 0xffu);
    p[off + 1] = (unsigned char)((v >> 8) & 0xffu);
    p[off + 2] = (unsigned char)((v >> 16) & 0xffu);
    p[off + 3] = (unsigned char)((v >> 24) & 0xffu);
}

/* ----------------------------------------------------------------- blocks */

static int block_is_used(unsigned char *img, int b) {
    size_t byte = SB_BITMAP_OFF + (size_t)(b >> 3);
    return (int)((rd8(img, byte) >> (unsigned)(b & 7)) & 1u);
}

static void block_mark(unsigned char *img, int b, int used) {
    size_t byte = SB_BITMAP_OFF + (size_t)(b >> 3);
    unsigned bit = 1u << (unsigned)(b & 7);
    unsigned v = rd8(img, byte);
    if (used) {
        v |= bit;
    } else {
        v &= (~bit & 0xffu);
    }
    wr8(img, byte, v);
}

static int count_free(unsigned char *img) {
    int n = 0;
    for (int b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_is_used(img, b)) n++;
    }
    return n;
}

static int alloc_block(unsigned char *img) {
    for (int b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!block_is_used(img, b)) {
            block_mark(img, b, 1);
            memset(img + DATA_BASE + (size_t)b * FS_BLOCK_SIZE, 0,
                   (size_t)FS_BLOCK_SIZE);
            return b;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ inodes */

static unsigned char *inode_at(unsigned char *img, int ino) {
    return img + INODE_BASE + (size_t)ino * INODE_REC;
}

static unsigned char *ent_at(unsigned char *img, int dir, int slot) {
    return inode_at(img, dir) + INO_ENT_OFF + (size_t)slot * ENT_REC;
}

static unsigned char *block_ptr(unsigned char *img, unsigned char *ip,
                                size_t block_index) {
    int b = (int)rd8(ip, INO_BLKS_OFF + block_index);
    return img + DATA_BASE + (size_t)b * FS_BLOCK_SIZE;
}

static size_t inode_size(unsigned char *ip) {
    return (size_t)rd32(ip, INO_SIZE_OFF);
}

static void set_inode_size(unsigned char *ip, size_t size) {
    wr32(ip, INO_SIZE_OFF, (unsigned)size);
}

/* Release an inode and every block it covers.  Directories own no blocks. */
static void release_inode(unsigned char *img, int ino) {
    unsigned char *ip = inode_at(img, ino);
    if (rd8(ip, INO_TYPE_OFF) == FS_FILE) {
        size_t nb = (inode_size(ip) + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
        if (nb > (size_t)FS_MAX_FILE_BLOCKS) nb = (size_t)FS_MAX_FILE_BLOCKS;
        for (size_t i = 0; i < nb; i++) {
            int b = (int)rd8(ip, INO_BLKS_OFF + i);
            if (b >= 0 && b < FS_MAX_BLOCKS) block_mark(img, b, 0);
            wr8(ip, INO_BLKS_OFF + i, 0u);
        }
    }
    memset(ip, 0, INODE_REC);
}

/* ------------------------------------------------------------- dir entries */

static int name_char_ok(char c) {
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= 'a' && c <= 'z') return 1;
    if (c >= '0' && c <= '9') return 1;
    return c == '_' || c == '-';
}

static int name_eq(const unsigned char *ent, const char *name, size_t len) {
    size_t i = 0;
    while (i < (size_t)FS_MAX_NAME && ent[ENT_NAME_OFF + i] != 0) i++;
    if (i != len) return 0;
    return memcmp(ent + ENT_NAME_OFF, name, len) == 0;
}

/* Return the child inode of a matching entry, or -1. */
static int dir_find(unsigned char *img, int dir, const char *name, size_t len,
                    int *slot_out) {
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        unsigned char *e = ent_at(img, dir, i);
        if (e[ENT_NAME_OFF] == 0) continue;
        if (name_eq(e, name, len)) {
            if (slot_out != NULL) *slot_out = i;
            return (int)rd8(e, ENT_CHILD_OFF);
        }
    }
    return -1;
}

static int dir_count(unsigned char *img, int dir) {
    int n = 0;
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        if (ent_at(img, dir, i)[ENT_NAME_OFF] != 0) n++;
    }
    return n;
}

/* Caller guarantees a free slot exists. */
static void dir_add(unsigned char *img, int dir, const char *name, size_t len,
                    int child) {
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        unsigned char *e = ent_at(img, dir, i);
        if (e[ENT_NAME_OFF] == 0) {
            memset(e, 0, ENT_REC);
            memcpy(e + ENT_NAME_OFF, name, len);
            wr8(e, ENT_CHILD_OFF, (unsigned)child);
            return;
        }
    }
}

static void dir_clear(unsigned char *img, int dir, int slot) {
    memset(ent_at(img, dir, slot), 0, ENT_REC);
}

/* ------------------------------------------------------------- path parsing */

static int parse_path(const char *path, parsed_path *out) {
    size_t len;
    size_t i;
    int n = 0;

    if (path == NULL) return -FS_EINVAL;
    len = strlen(path);
    if (len == 0 || len > (size_t)FS_MAX_PATH) return -FS_EINVAL;
    if (path[0] != '/') return -FS_EINVAL;

    i = 1;
    while (i < len) {
        size_t start = i;
        size_t clen;

        while (i < len && path[i] != '/') i++;
        clen = i - start;
        if (clen == 0 || clen > (size_t)FS_MAX_NAME) return -FS_EINVAL;
        if (n >= FS_MAX_DEPTH - 1) return -FS_EINVAL;
        for (size_t k = 0; k < clen; k++) {
            if (!name_char_ok(path[start + k])) return -FS_EINVAL;
        }
        memcpy(out->name[n], path + start, clen);
        out->name[n][clen] = '\0';
        n++;
        if (i < len) {
            i++; /* consume '/' */
            if (i == len) return -FS_EINVAL; /* trailing slash */
        }
    }
    out->ncomp = n;
    return 0;
}

/* Walk every component but the last; *parent_out is the containing directory. */
static int walk_parent(unsigned char *img, const parsed_path *p,
                       int *parent_out) {
    int cur = 0;

    for (int i = 0; i < p->ncomp - 1; i++) {
        int child = dir_find(img, cur, p->name[i], strlen(p->name[i]), NULL);
        if (child < 0) return -FS_ENOENT;
        if (rd8(inode_at(img, child), INO_TYPE_OFF) != FS_DIR) {
            return -FS_ENOTDIR;
        }
        cur = child;
    }
    *parent_out = cur;
    return 0;
}

/* Resolve a non-root path (p->ncomp >= 1) to its inode. */
static int lookup_path(unsigned char *img, const parsed_path *p, int *ino_out) {
    int parent;
    int rc;
    const char *leaf;
    int child;

    rc = walk_parent(img, p, &parent);
    if (rc != 0) return rc;
    leaf = p->name[p->ncomp - 1];
    child = dir_find(img, parent, leaf, strlen(leaf), NULL);
    if (child < 0) return -FS_ENOENT;
    *ino_out = child;
    return 0;
}

/* ------------------------------------------------------------- file ranges */

static void read_range(unsigned char *img, unsigned char *ip, size_t off,
                       unsigned char *dst, size_t n) {
    while (n > 0) {
        size_t bi = off / FS_BLOCK_SIZE;
        size_t bo = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        if (chunk > n) chunk = n;
        memcpy(dst, block_ptr(img, ip, bi) + bo, chunk);
        dst += chunk;
        off += chunk;
        n -= chunk;
    }
}

static void write_range(unsigned char *img, unsigned char *ip, size_t off,
                        const unsigned char *src, size_t n) {
    while (n > 0) {
        size_t bi = off / FS_BLOCK_SIZE;
        size_t bo = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        if (chunk > n) chunk = n;
        memcpy(block_ptr(img, ip, bi) + bo, src, chunk);
        src += chunk;
        off += chunk;
        n -= chunk;
    }
}

static void zero_range(unsigned char *img, unsigned char *ip, size_t off,
                       size_t n) {
    while (n > 0) {
        size_t bi = off / FS_BLOCK_SIZE;
        size_t bo = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - bo;
        if (chunk > n) chunk = n;
        memset(block_ptr(img, ip, bi) + bo, 0, chunk);
        off += chunk;
        n -= chunk;
    }
}

/* ----------------------------------------------------------------- handles */

static handle_slot *find_slot(int fd) {
    int slot;
    unsigned gen;

    if (fd < 0) return NULL;
    slot = fd % FS_MAX_OPEN;
    gen = (unsigned)fd / (unsigned)FS_MAX_OPEN;
    if (!g_slots[slot].used || g_slots[slot].gen != gen) return NULL;
    return &g_slots[slot];
}

static int count_handles(int ino) {
    int n = 0;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (g_slots[i].used && g_slots[i].ino == ino) n++;
    }
    return n;
}

/* --------------------------------------------------------------- creation */

static int create_common(void *image, const char *path, int type) {
    unsigned char *img = (unsigned char *)image;
    parsed_path p;
    int parent;
    int ino = -1;
    int rc;
    const char *leaf;
    size_t llen;

    if (img == NULL) return -FS_EINVAL;
    rc = parse_path(path, &p);
    if (rc != 0) return rc;
    if (p.ncomp == 0) return -FS_EEXIST; /* root already exists */
    rc = walk_parent(img, &p, &parent);
    if (rc != 0) return rc;

    leaf = p.name[p.ncomp - 1];
    llen = strlen(leaf);
    if (dir_find(img, parent, leaf, llen, NULL) >= 0) return -FS_EEXIST;
    if (dir_count(img, parent) >= FS_MAX_DIRENTS) return -FS_ENOSPC;

    for (int i = 0; i < FS_MAX_INODES; i++) {
        if (rd8(inode_at(img, i), INO_TYPE_OFF) == 0) {
            ino = i;
            break;
        }
    }
    if (ino < 0) return -FS_ENOSPC;

    {
        unsigned char *ip = inode_at(img, ino);
        memset(ip, 0, INODE_REC);
        wr8(ip, INO_TYPE_OFF, (unsigned)type);
        wr8(ip, INO_LINK_OFF, 1u);
        set_inode_size(ip, 0);
        dir_add(img, parent, leaf, llen, ino);
    }
    return 0;
}

/* -------------------------------------------------------------------- API */

size_t fs_image_size(void) {
    return (size_t)FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len) {
    unsigned char *img = (unsigned char *)image;
    unsigned char *root;

    if (img == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;

    memset(img, 0, (size_t)FS_IMAGE_SIZE);
    wr32(img, SB_MAGIC_OFF, FS_MAGIC);

    root = inode_at(img, 0);
    wr8(root, INO_TYPE_OFF, FS_DIR);
    wr8(root, INO_LINK_OFF, 1u);
    set_inode_size(root, 0);

    /* Every inode is gone; any handle left over must not stay usable. */
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        g_slots[i].used = 0;
        g_slots[i].ino = -1;
        g_slots[i].gen = 0;
    }
    g_nopen = 0;
    return 0;
}

int fs_mount(void *image, size_t len) {
    unsigned char *img = (unsigned char *)image;

    if (img == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;
    if (g_nopen > 0) return -FS_EBUSY;
    if (rd32(img, SB_MAGIC_OFF) != FS_MAGIC) return -FS_EINVAL;
    return 0;
}

int fs_unmount(void *image) {
    if (image == NULL) return -FS_EINVAL;
    if (g_nopen > 0) return -FS_EBUSY;
    return 0;
}

int fs_mkdir(void *image, const char *path) {
    return create_common(image, path, FS_DIR);
}

int fs_create(void *image, const char *path) {
    return create_common(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path) {
    unsigned char *img = (unsigned char *)image;
    parsed_path p;
    int parent;
    int slot = -1;
    int child;
    int rc;
    const char *leaf;

    if (img == NULL) return -FS_EINVAL;
    rc = parse_path(path, &p);
    if (rc != 0) return rc;
    if (p.ncomp == 0) return -FS_EISDIR; /* unlink accepts files only */
    rc = walk_parent(img, &p, &parent);
    if (rc != 0) return rc;

    leaf = p.name[p.ncomp - 1];
    child = dir_find(img, parent, leaf, strlen(leaf), &slot);
    if (child < 0) return -FS_ENOENT;
    if (rd8(inode_at(img, child), INO_TYPE_OFF) == FS_DIR) return -FS_EISDIR;

    dir_clear(img, parent, slot);

    if (count_handles(child) == 0) {
        release_inode(img, child);
    } else {
        wr8(inode_at(img, child), INO_LINK_OFF, 0u);
    }
    return 0;
}

int fs_rmdir(void *image, const char *path) {
    unsigned char *img = (unsigned char *)image;
    parsed_path p;
    int parent;
    int slot = -1;
    int child;
    int rc;
    const char *leaf;
    unsigned char *ip;

    if (img == NULL) return -FS_EINVAL;
    rc = parse_path(path, &p);
    if (rc != 0) return rc;
    if (p.ncomp == 0) return -FS_EINVAL; /* the root cannot be removed */
    rc = walk_parent(img, &p, &parent);
    if (rc != 0) return rc;

    leaf = p.name[p.ncomp - 1];
    child = dir_find(img, parent, leaf, strlen(leaf), &slot);
    if (child < 0) return -FS_ENOENT;
    ip = inode_at(img, child);
    if (rd8(ip, INO_TYPE_OFF) != FS_DIR) return -FS_ENOTDIR;
    if (dir_count(img, child) > 0) return -FS_ENOTEMPTY;

    dir_clear(img, parent, slot);
    release_inode(img, child);
    return 0;
}

int fs_open(void *image, const char *path) {
    unsigned char *img = (unsigned char *)image;
    parsed_path p;
    int ino;
    int slot = -1;
    int rc;
    unsigned gen;

    if (img == NULL) return -FS_EINVAL;
    rc = parse_path(path, &p);
    if (rc != 0) return rc;
    if (p.ncomp == 0) return -FS_EISDIR; /* root is a directory */
    rc = lookup_path(img, &p, &ino);
    if (rc != 0) return rc;
    if (rd8(inode_at(img, ino), INO_TYPE_OFF) != FS_FILE) return -FS_EISDIR;

    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (!g_slots[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -FS_EMFILE;

    gen = g_next_gen++;
    g_slots[slot].used = 1;
    g_slots[slot].ino = ino;
    g_slots[slot].gen = gen;
    g_nopen++;
    return (int)(gen * (unsigned)FS_MAX_OPEN + (unsigned)slot);
}

int fs_close(void *image, int fd) {
    unsigned char *img = (unsigned char *)image;
    handle_slot *s;
    int ino;
    unsigned char *ip;

    if (img == NULL) return -FS_EINVAL;
    s = find_slot(fd);
    if (s == NULL) return -FS_EBADF;

    ino = s->ino;
    s->used = 0;
    s->ino = -1;
    s->gen = 0;
    g_nopen--;

    ip = inode_at(img, ino);
    if (count_handles(ino) == 0 && rd8(ip, INO_LINK_OFF) == 0) {
        release_inode(img, ino);
    }
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off) {
    unsigned char *img = (unsigned char *)image;
    handle_slot *s;
    unsigned char *ip;
    size_t size;
    size_t n;

    if (img == NULL) return -FS_EINVAL;
    s = find_slot(fd);
    if (s == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;

    ip = inode_at(img, s->ino);
    size = inode_size(ip);
    if (off >= size) return 0;
    n = len;
    if (n > size - off) n = size - off;
    read_range(img, ip, off, (unsigned char *)buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off) {
    unsigned char *img = (unsigned char *)image;
    handle_slot *s;
    unsigned char *ip;
    size_t size;
    size_t end;
    size_t need;
    size_t have;

    if (img == NULL) return -FS_EINVAL;
    s = find_slot(fd);
    if (s == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (off > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;
    if (len > (size_t)FS_MAX_FILE_BYTES - off) return -FS_EFBIG;

    ip = inode_at(img, s->ino);
    size = inode_size(ip);
    end = off + len;
    need = (end + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
    have = (size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;

    if (need > have) {
        size_t freeb = (size_t)count_free(img);
        if (need - have > freeb) return -FS_ENOSPC;
    }

    for (size_t bi = have; bi < need; bi++) {
        int b = alloc_block(img);
        wr8(ip, INO_BLKS_OFF + bi, (unsigned)b);
    }
    if (off > size) zero_range(img, ip, size, off - size);
    write_range(img, ip, off, (const unsigned char *)buf, len);
    if (end > size) set_inode_size(ip, end);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size) {
    unsigned char *img = (unsigned char *)image;
    handle_slot *s;
    unsigned char *ip;
    size_t old;
    size_t need;
    size_t have;

    if (img == NULL) return -FS_EINVAL;
    s = find_slot(fd);
    if (s == NULL) return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;

    ip = inode_at(img, s->ino);
    old = inode_size(ip);
    if (size == old) return 0;

    need = (size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
    have = (old + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;

    if (size > old) {
        if (need > have) {
            size_t freeb = (size_t)count_free(img);
            if (need - have > freeb) return -FS_ENOSPC;
            for (size_t bi = have; bi < need; bi++) {
                int b = alloc_block(img);
                wr8(ip, INO_BLKS_OFF + bi, (unsigned)b);
            }
        }
        zero_range(img, ip, old, size - old);
    } else {
        for (size_t bi = need; bi < have; bi++) {
            int b = (int)rd8(ip, INO_BLKS_OFF + bi);
            if (b >= 0 && b < FS_MAX_BLOCKS) block_mark(img, b, 0);
            wr8(ip, INO_BLKS_OFF + bi, 0u);
        }
    }
    set_inode_size(ip, size);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st) {
    unsigned char *img = (unsigned char *)image;
    parsed_path p;
    int ino;
    int rc;
    unsigned char *ip;

    if (img == NULL || st == NULL) return -FS_EINVAL;
    rc = parse_path(path, &p);
    if (rc != 0) return rc;

    if (p.ncomp == 0) {
        ino = 0;
    } else {
        rc = lookup_path(img, &p, &ino);
        if (rc != 0) return rc;
    }
    ip = inode_at(img, ino);
    st->type = (int)rd8(ip, INO_TYPE_OFF);
    st->size = (st->type == FS_FILE) ? inode_size(ip) : 0;
    return 0;
}

int fs_free_blocks(void *image) {
    unsigned char *img = (unsigned char *)image;

    if (img == NULL) return -FS_EINVAL;
    return count_free(img);
}
