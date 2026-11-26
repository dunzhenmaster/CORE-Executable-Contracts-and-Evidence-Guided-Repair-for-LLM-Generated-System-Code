#include "fs.h"

#include <stdint.h>
#include <string.h>

/*
 * Tiny in-memory file system.
 *
 * On-image layout:
 *   [0, 64)                        superblock
 *   [64, 64 + 16 * inode_size)     inode table
 *   [data_off, data_off + 4096)    data blocks (64 blocks of 64 bytes)
 *
 * All persistent state is stored in the caller-provided image.  Only the
 * open-handle table is session state; it must be empty whenever the image is
 * mounted or unmounted.
 */

#define FS_MAGIC        0x46534d31u
#define FS_ROOT_INO     0
#define FS_INODE_OFF    64
#define FS_MAX_COMP     (FS_MAX_DEPTH - 1)

typedef struct {
    char name[FS_MAX_NAME + 1];
    uint8_t ino;
    uint8_t used;
} fs_dirent;

typedef struct {
    uint8_t used;
    uint8_t type;
    uint16_t links;
    uint32_t size;
    uint32_t blocks[FS_MAX_FILE_BLOCKS];
    fs_dirent ents[FS_MAX_DIRENTS];
} fs_inode;

typedef struct {
    uint32_t magic;
    uint32_t root;
} fs_super;

#define FS_INODE_BYTES ((size_t)sizeof(fs_inode) * (size_t)FS_MAX_INODES)
#define FS_DATA_OFF    ((size_t)FS_INODE_OFF + FS_INODE_BYTES)

_Static_assert(FS_DATA_OFF + (size_t)FS_MAX_BLOCKS * (size_t)FS_BLOCK_SIZE
                   <= (size_t)FS_IMAGE_SIZE,
               "file system metadata and data blocks must fit in the image");
_Static_assert(FS_INODE_OFF % 4 == 0, "inode table must be aligned");

typedef struct {
    int used;
    void *image;
    int ino;
} fs_handle;

static fs_handle fs_handles[FS_MAX_OPEN];

/* ------------------------------------------------------------------ */
/* Raw image access                                                    */
/* ------------------------------------------------------------------ */

static fs_super *fs_super_ptr(void *image) {
    return (fs_super *)image;
}

static fs_inode *fs_inode_ptr(void *image, int ino) {
    unsigned char *p = (unsigned char *)image + FS_INODE_OFF;
    return (fs_inode *)(void *)(p + (size_t)ino * sizeof(fs_inode));
}

static unsigned char *fs_block_ptr(void *image, uint32_t blk) {
    unsigned char *p = (unsigned char *)image + FS_DATA_OFF;
    return p + (size_t)(blk - 1u) * (size_t)FS_BLOCK_SIZE;
}

static int fs_image_ok(const void *image) {
    const fs_super *sb;

    if (image == NULL) return -FS_EINVAL;
    sb = (const fs_super *)image;
    if (sb->magic != FS_MAGIC || sb->root != 0u) return -FS_EINVAL;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Path parsing                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name[FS_MAX_COMP];
    size_t len[FS_MAX_COMP];
    int n; /* number of named components; 0 for "/" */
} fs_path;

static int fs_name_char(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static int fs_split_path(const char *path, fs_path *ps) {
    size_t total, i;

    if (path == NULL) return -FS_EINVAL;
    if (path[0] != '/') return -FS_EINVAL;

    total = strlen(path);
    if (total > (size_t)FS_MAX_PATH) return -FS_EINVAL;

    ps->n = 0;
    if (total == 1u) return 0; /* "/" */

    if (path[total - 1u] == '/') return -FS_EINVAL;

    i = 1u;
    while (i < total) {
        size_t start = i;

        if (ps->n >= FS_MAX_COMP) return -FS_EINVAL;
        while (i < total && path[i] != '/') {
            if (!fs_name_char((unsigned char)path[i])) return -FS_EINVAL;
            i++;
        }
        if (i == start) return -FS_EINVAL; /* empty component ("//") */
        if (i - start > (size_t)FS_MAX_NAME) return -FS_EINVAL;

        ps->name[ps->n] = path + start;
        ps->len[ps->n] = i - start;
        ps->n++;

        if (i < total) {
            i++; /* skip '/' */
            if (i == total) return -FS_EINVAL;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Directory entries                                                   */
/* ------------------------------------------------------------------ */

static int fs_find_dirent(const fs_inode *dir, const char *name, size_t len,
                          int *out) {
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (!dir->ents[i].used) continue;
        if (strlen(dir->ents[i].name) == len &&
            memcmp(dir->ents[i].name, name, len) == 0) {
            *out = i;
            return 0;
        }
    }
    return -1;
}

static int fs_dir_count(const fs_inode *dir) {
    int i, n = 0;

    for (i = 0; i < FS_MAX_DIRENTS; i++)
        if (dir->ents[i].used) n++;
    return n;
}

static int fs_add_dirent(fs_inode *dir, const char *name, size_t len, int ino) {
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (dir->ents[i].used) continue;
        memcpy(dir->ents[i].name, name, len);
        dir->ents[i].name[len] = '\0';
        dir->ents[i].ino = (uint8_t)ino;
        dir->ents[i].used = 1;
        return 0;
    }
    return -FS_ENOSPC;
}

static void fs_remove_dirent(fs_inode *dir, int idx) {
    memset(&dir->ents[idx], 0, sizeof(dir->ents[idx]));
}

/* ------------------------------------------------------------------ */
/* Blocks                                                              */
/* ------------------------------------------------------------------ */

static void fs_mark_used_blocks(void *image,
                                unsigned char used[FS_MAX_BLOCKS + 1]) {
    int i, j;

    memset(used, 0, (size_t)FS_MAX_BLOCKS + 1u);
    for (i = 0; i < FS_MAX_INODES; i++) {
        fs_inode *ip = fs_inode_ptr(image, i);
        if (!ip->used) continue;
        for (j = 0; j < FS_MAX_FILE_BLOCKS; j++) {
            uint32_t b = ip->blocks[j];
            if (b >= 1u && b <= (uint32_t)FS_MAX_BLOCKS) used[b] = 1;
        }
    }
}

static int fs_free_block_count(void *image) {
    unsigned char used[FS_MAX_BLOCKS + 1];
    int b, n = 0;

    fs_mark_used_blocks(image, used);
    for (b = 1; b <= FS_MAX_BLOCKS; b++)
        if (!used[b]) n++;
    return n;
}

/*
 * Ensure blocks [0, want) of `ip` are allocated and zero-initialised.
 * Validates availability before touching any block pointer.
 */
static int fs_alloc_blocks(void *image, fs_inode *ip, size_t want) {
    unsigned char used[FS_MAX_BLOCKS + 1];
    size_t i;
    int b, need = 0, freecnt = 0;

    if (want > (size_t)FS_MAX_FILE_BLOCKS) return -FS_EFBIG;

    fs_mark_used_blocks(image, used);
    for (i = 0; i < want; i++)
        if (ip->blocks[i] == 0u) need++;
    for (b = 1; b <= FS_MAX_BLOCKS; b++)
        if (!used[b]) freecnt++;
    if (need > freecnt) return -FS_ENOSPC;

    for (i = 0; i < want; i++) {
        if (ip->blocks[i] != 0u) continue;
        for (b = 1; b <= FS_MAX_BLOCKS; b++) {
            if (!used[b]) {
                used[b] = 1;
                ip->blocks[i] = (uint32_t)b;
                memset(fs_block_ptr(image, (uint32_t)b), 0,
                       (size_t)FS_BLOCK_SIZE);
                break;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Inodes and handles                                                  */
/* ------------------------------------------------------------------ */

static int fs_inode_is_open(void *image, int ino) {
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (fs_handles[i].used && fs_handles[i].image == image &&
            fs_handles[i].ino == ino)
            return 1;
    }
    return 0;
}

static int fs_any_handle(void) {
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++)
        if (fs_handles[i].used) return 1;
    return 0;
}

static int fs_alloc_inode(void *image) {
    int i;

    for (i = 0; i < FS_MAX_INODES; i++) {
        fs_inode *ip = fs_inode_ptr(image, i);
        if (!ip->used) {
            memset(ip, 0, sizeof(*ip));
            ip->used = 1;
            return i;
        }
    }
    return -1;
}

static void fs_free_inode(void *image, int ino) {
    memset(fs_inode_ptr(image, ino), 0, sizeof(fs_inode));
}

static int fs_handle_ino(void *image, int fd, int *ino) {
    if (fd < 0 || fd >= FS_MAX_OPEN) return -FS_EBADF;
    if (!fs_handles[fd].used || fs_handles[fd].image != image)
        return -FS_EBADF;
    *ino = fs_handles[fd].ino;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Path resolution                                                     */
/* ------------------------------------------------------------------ */

/* Resolve all but the final component.  The resulting inode must be a dir. */
static int fs_resolve_parent(void *image, const fs_path *ps, int *pino) {
    int cur = FS_ROOT_INO;
    int i;

    for (i = 0; i + 1 < ps->n; i++) {
        fs_inode *d;
        int ent;

        if (cur >= FS_MAX_INODES) return -FS_ENOENT;
        d = fs_inode_ptr(image, cur);
        if (!d->used || d->type != FS_DIR) return -FS_ENOTDIR;
        if (fs_find_dirent(d, ps->name[i], ps->len[i], &ent) < 0)
            return -FS_ENOENT;
        cur = (int)d->ents[ent].ino;
    }

    if (cur >= FS_MAX_INODES) return -FS_ENOENT;
    {
        fs_inode *d = fs_inode_ptr(image, cur);
        if (!d->used || d->type != FS_DIR) return -FS_ENOTDIR;
    }
    *pino = cur;
    return 0;
}

static int fs_resolve_path(void *image, const fs_path *ps, int *out) {
    int cur = FS_ROOT_INO;
    int i;

    for (i = 0; i < ps->n; i++) {
        fs_inode *d;
        int ent;

        if (cur >= FS_MAX_INODES) return -FS_ENOENT;
        d = fs_inode_ptr(image, cur);
        if (!d->used || d->type != FS_DIR) return -FS_ENOTDIR;
        if (fs_find_dirent(d, ps->name[i], ps->len[i], &ent) < 0)
            return -FS_ENOENT;
        cur = (int)d->ents[ent].ino;
    }

    if (cur >= FS_MAX_INODES) return -FS_ENOENT;
    *out = cur;
    return 0;
}

/* ------------------------------------------------------------------ */
/* File byte ranges                                                    */
/* ------------------------------------------------------------------ */

static void fs_zero_range(void *image, const fs_inode *ip, size_t from,
                          size_t to) {
    while (from < to) {
        size_t idx = from / (size_t)FS_BLOCK_SIZE;
        size_t inoff = from % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - inoff;
        uint32_t blk;

        if (idx >= (size_t)FS_MAX_FILE_BLOCKS) return;
        if (chunk > to - from) chunk = to - from;
        blk = ip->blocks[idx];
        if (blk >= 1u && blk <= (uint32_t)FS_MAX_BLOCKS)
            memset(fs_block_ptr(image, blk) + inoff, 0, chunk);
        from += chunk;
    }
}

static void fs_copy_in(void *image, const fs_inode *ip, size_t off,
                       const void *buf, size_t len) {
    const unsigned char *src = (const unsigned char *)buf;
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        size_t idx = pos / (size_t)FS_BLOCK_SIZE;
        size_t inoff = pos % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - inoff;
        uint32_t blk;

        if (idx >= (size_t)FS_MAX_FILE_BLOCKS) return;
        if (chunk > len - done) chunk = len - done;
        blk = ip->blocks[idx];
        if (blk >= 1u && blk <= (uint32_t)FS_MAX_BLOCKS)
            memcpy(fs_block_ptr(image, blk) + inoff, src + done, chunk);
        done += chunk;
    }
}

static void fs_copy_out(void *image, const fs_inode *ip, size_t off, void *buf,
                        size_t len) {
    unsigned char *dst = (unsigned char *)buf;
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        size_t idx = pos / (size_t)FS_BLOCK_SIZE;
        size_t inoff = pos % (size_t)FS_BLOCK_SIZE;
        size_t chunk = (size_t)FS_BLOCK_SIZE - inoff;
        uint32_t blk;

        if (idx >= (size_t)FS_MAX_FILE_BLOCKS) {
            memset(dst + done, 0, len - done);
            return;
        }
        if (chunk > len - done) chunk = len - done;
        blk = ip->blocks[idx];
        if (blk >= 1u && blk <= (uint32_t)FS_MAX_BLOCKS)
            memcpy(dst + done, fs_block_ptr(image, blk) + inoff, chunk);
        else
            memset(dst + done, 0, chunk);
        done += chunk;
    }
}

/* ------------------------------------------------------------------ */
/* Creation helper                                                     */
/* ------------------------------------------------------------------ */

static int fs_create_obj(void *image, const char *path, int type) {
    fs_path ps;
    fs_inode *parent;
    int rc, pino, ent, ino;
    size_t name_len;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_split_path(path, &ps);
    if (rc < 0) return rc;
    if (ps.n == 0) return -FS_EINVAL;

    rc = fs_resolve_parent(image, &ps, &pino);
    if (rc < 0) return rc;
    parent = fs_inode_ptr(image, pino);

    name_len = ps.len[ps.n - 1];
    if (fs_find_dirent(parent, ps.name[ps.n - 1], name_len, &ent) == 0)
        return -FS_EEXIST;
    if (fs_dir_count(parent) >= FS_MAX_DIRENTS) return -FS_ENOSPC;

    ino = fs_alloc_inode(image);
    if (ino < 0) return -FS_ENOSPC;

    {
        fs_inode *ip = fs_inode_ptr(image, ino);
        ip->type = (uint8_t)type;
        ip->links = 1;
        ip->size = 0;
    }

    rc = fs_add_dirent(parent, ps.name[ps.n - 1], name_len, ino);
    if (rc < 0) {
        fs_free_inode(image, ino);
        return rc;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

size_t fs_image_size(void) {
    return (size_t)FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len) {
    fs_super *sb;
    fs_inode *root;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;

    memset(image, 0, (size_t)FS_IMAGE_SIZE);

    sb = fs_super_ptr(image);
    sb->magic = FS_MAGIC;
    sb->root = (uint32_t)FS_ROOT_INO;

    root = fs_inode_ptr(image, FS_ROOT_INO);
    root->used = 1;
    root->type = FS_DIR;
    root->links = 1;
    root->size = 0;

    return 0;
}

int fs_mount(void *image, size_t len) {
    int rc;

    if (image == NULL || len != (size_t)FS_IMAGE_SIZE) return -FS_EINVAL;
    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    if (fs_any_handle()) return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image) {
    int rc;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    if (fs_any_handle()) return -FS_EBUSY;
    return 0;
}

int fs_mkdir(void *image, const char *path) {
    return fs_create_obj(image, path, FS_DIR);
}

int fs_create(void *image, const char *path) {
    return fs_create_obj(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path) {
    fs_path ps;
    fs_inode *parent, *ip;
    int rc, pino, ent, ino;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_split_path(path, &ps);
    if (rc < 0) return rc;
    if (ps.n == 0) return -FS_EINVAL;

    rc = fs_resolve_parent(image, &ps, &pino);
    if (rc < 0) return rc;
    parent = fs_inode_ptr(image, pino);

    if (fs_find_dirent(parent, ps.name[ps.n - 1], ps.len[ps.n - 1], &ent) < 0)
        return -FS_ENOENT;

    ino = (int)parent->ents[ent].ino;
    if (ino >= FS_MAX_INODES) return -FS_ENOENT;
    ip = fs_inode_ptr(image, ino);
    if (!ip->used) return -FS_ENOENT;
    if (ip->type == FS_DIR) return -FS_EISDIR;

    fs_remove_dirent(parent, ent);
    if (ip->links > 0u) ip->links--;
    if (ip->links == 0u && !fs_inode_is_open(image, ino))
        fs_free_inode(image, ino);
    return 0;
}

int fs_rmdir(void *image, const char *path) {
    fs_path ps;
    fs_inode *parent, *ip;
    int rc, pino, ent, ino;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_split_path(path, &ps);
    if (rc < 0) return rc;
    if (ps.n == 0) return -FS_EINVAL;

    rc = fs_resolve_parent(image, &ps, &pino);
    if (rc < 0) return rc;
    parent = fs_inode_ptr(image, pino);

    if (fs_find_dirent(parent, ps.name[ps.n - 1], ps.len[ps.n - 1], &ent) < 0)
        return -FS_ENOENT;

    ino = (int)parent->ents[ent].ino;
    if (ino >= FS_MAX_INODES) return -FS_ENOENT;
    ip = fs_inode_ptr(image, ino);
    if (!ip->used) return -FS_ENOENT;
    if (ip->type != FS_DIR) return -FS_ENOTDIR;
    if (fs_dir_count(ip) != 0) return -FS_ENOTEMPTY;

    fs_remove_dirent(parent, ent);
    ip->links = 0;
    if (!fs_inode_is_open(image, ino)) fs_free_inode(image, ino);
    return 0;
}

int fs_open(void *image, const char *path) {
    fs_path ps;
    fs_inode *ip;
    int rc, ino, i;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_split_path(path, &ps);
    if (rc < 0) return rc;
    if (ps.n == 0) return -FS_EISDIR;

    rc = fs_resolve_path(image, &ps, &ino);
    if (rc < 0) return rc;

    ip = fs_inode_ptr(image, ino);
    if (!ip->used) return -FS_ENOENT;
    if (ip->type != FS_FILE) return -FS_EISDIR;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (!fs_handles[i].used) break;
    }
    if (i == FS_MAX_OPEN) return -FS_EMFILE;

    fs_handles[i].used = 1;
    fs_handles[i].image = image;
    fs_handles[i].ino = ino;
    return i;
}

int fs_close(void *image, int fd) {
    fs_inode *ip;
    int rc, ino;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    if (fd < 0 || fd >= FS_MAX_OPEN) return -FS_EBADF;
    if (!fs_handles[fd].used || fs_handles[fd].image != image)
        return -FS_EBADF;

    ino = fs_handles[fd].ino;
    fs_handles[fd].used = 0;
    fs_handles[fd].image = NULL;
    fs_handles[fd].ino = -1;

    ip = fs_inode_ptr(image, ino);
    if (ip->used && ip->links == 0u && !fs_inode_is_open(image, ino))
        fs_free_inode(image, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off) {
    fs_inode *ip;
    int rc, ino;
    size_t size, n;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_handle_ino(image, fd, &ino);
    if (rc < 0) return rc;

    ip = fs_inode_ptr(image, ino);
    if (!ip->used || ip->type != FS_FILE) return -FS_EBADF;

    if (len == 0u) return 0;
    if (buf == NULL) return -FS_EINVAL;

    size = (size_t)ip->size;
    if (off >= size) return 0;

    n = size - off;
    if (n > len) n = len;
    fs_copy_out(image, ip, off, buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off) {
    fs_inode *ip;
    int rc, ino;
    size_t old_size, end, new_size, cur_blocks, new_blocks;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_handle_ino(image, fd, &ino);
    if (rc < 0) return rc;

    ip = fs_inode_ptr(image, ino);
    if (!ip->used || ip->type != FS_FILE) return -FS_EBADF;

    if (len == 0u) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (off > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;
    if (len > (size_t)FS_MAX_FILE_BYTES - off) return -FS_EFBIG;

    old_size = (size_t)ip->size;
    end = off + len;
    new_size = end > old_size ? end : old_size;
    cur_blocks = (old_size + (size_t)FS_BLOCK_SIZE - 1u) /
                 (size_t)FS_BLOCK_SIZE;
    new_blocks = (new_size + (size_t)FS_BLOCK_SIZE - 1u) /
                 (size_t)FS_BLOCK_SIZE;

    if (new_blocks > cur_blocks) {
        rc = fs_alloc_blocks(image, ip, new_blocks);
        if (rc < 0) return rc;
    }
    if (new_size > old_size) {
        /* Zero the newly exposed range (holes and the gap before `off`). */
        fs_zero_range(image, ip, old_size, new_size);
    }
    fs_copy_in(image, ip, off, buf, len);
    ip->size = (uint32_t)new_size;
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size) {
    fs_inode *ip;
    int rc, ino;
    size_t old_size, new_blocks, i;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_handle_ino(image, fd, &ino);
    if (rc < 0) return rc;

    ip = fs_inode_ptr(image, ino);
    if (!ip->used || ip->type != FS_FILE) return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES) return -FS_EFBIG;

    old_size = (size_t)ip->size;
    if (size == old_size) return 0;

    new_blocks = (size + (size_t)FS_BLOCK_SIZE - 1u) / (size_t)FS_BLOCK_SIZE;

    if (size > old_size) {
        rc = fs_alloc_blocks(image, ip, new_blocks);
        if (rc < 0) return rc;
        /* Extension is zero-filled. */
        fs_zero_range(image, ip, old_size, size);
    } else {
        /* Whole blocks the new size no longer covers are released. */
        for (i = new_blocks; i < (size_t)FS_MAX_FILE_BLOCKS; i++)
            ip->blocks[i] = 0u;
    }

    ip->size = (uint32_t)size;
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath) {
    fs_path op, np;
    fs_inode *oparent, *nparent, *ip;
    int rc, oino, opino, npino, oent, nent;
    size_t old_len, new_len;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    rc = fs_split_path(oldpath, &op);
    if (rc < 0) return rc;
    rc = fs_split_path(newpath, &np);
    if (rc < 0) return rc;
    if (op.n == 0 || np.n == 0) return -FS_EINVAL;

    old_len = strlen(oldpath);
    new_len = strlen(newpath);

    rc = fs_resolve_path(image, &op, &oino);
    if (rc < 0) return rc;

    if (old_len == new_len && memcmp(oldpath, newpath, old_len) == 0)
        return 0; /* same path: no-op */

    /* A directory cannot be moved inside itself. */
    ip = fs_inode_ptr(image, oino);
    if (ip->type == FS_DIR && new_len > old_len &&
        memcmp(newpath, oldpath, old_len) == 0 && newpath[old_len] == '/')
        return -FS_EINVAL;

    rc = fs_resolve_parent(image, &op, &opino);
    if (rc < 0) return rc;
    oparent = fs_inode_ptr(image, opino);
    if (fs_find_dirent(oparent, op.name[op.n - 1], op.len[op.n - 1], &oent) < 0)
        return -FS_ENOENT;

    rc = fs_resolve_parent(image, &np, &npino);
    if (rc < 0) return rc;
    nparent = fs_inode_ptr(image, npino);
    if (fs_find_dirent(nparent, np.name[np.n - 1], np.len[np.n - 1], &nent) == 0)
        return -FS_EEXIST;

    if (opino != npino && fs_dir_count(nparent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    fs_remove_dirent(oparent, oent);
    rc = fs_add_dirent(nparent, np.name[np.n - 1], np.len[np.n - 1], oino);
    if (rc < 0) {
        /* Cannot happen after the capacity check; restore on principle. */
        fs_add_dirent(oparent, op.name[op.n - 1], op.len[op.n - 1], oino);
        return rc;
    }
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st) {
    fs_path ps;
    fs_inode *ip;
    int rc, ino;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    if (st == NULL) return -FS_EINVAL;

    rc = fs_split_path(path, &ps);
    if (rc < 0) return rc;

    rc = fs_resolve_path(image, &ps, &ino);
    if (rc < 0) return rc;

    ip = fs_inode_ptr(image, ino);
    if (!ip->used) return -FS_ENOENT;

    st->type = (int)ip->type;
    st->size = (ip->type == FS_FILE) ? (size_t)ip->size : 0;
    return 0;
}

int fs_free_blocks(void *image) {
    int rc;

    rc = fs_image_ok(image);
    if (rc < 0) return rc;
    return fs_free_block_count(image);
}
