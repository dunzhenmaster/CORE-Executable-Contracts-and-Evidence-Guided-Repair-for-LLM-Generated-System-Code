#include <string.h>
#include <stdint.h>

#include "fs.h"

/*
 * On-disk (in-image) layout
 * -------------------------
 *   0 .. 255     superblock (magic, counters, block map, handle table)
 *   256 .. 2559  inode table: FS_MAX_INODES inodes of 144 bytes each
 *   4096 .. 8191 data blocks: FS_MAX_BLOCKS blocks of FS_BLOCK_SIZE bytes
 *
 * All state, including the open-handle table, lives in the caller image.
 * No system allocator, threads, signals or I/O are used.
 */

#define FS_MAGIC      0x4653494Du /* 'FSIM' */
#define NO_BLOCK      0xFFu
#define INODE_OFF     256u
#define INODE_SIZE    144u
#define DATA_OFF      4096u
#define MAX_COMPS     (FS_MAX_DEPTH - 1) /* components below the root */

typedef struct {
    uint8_t ino;
    char    name[FS_MAX_NAME + 1];
} fs_dirent; /* 17 bytes */

typedef struct {
    uint8_t   type;       /* 0 = free, FS_FILE, FS_DIR */
    uint8_t   open_count;
    uint8_t   unlinked;   /* name removed, waiting for last close */
    uint8_t   reserved;
    uint32_t  size;
    uint8_t   blocks[FS_MAX_FILE_BLOCKS]; /* NO_BLOCK when unused */
    fs_dirent dirents[FS_MAX_DIRENTS];
} fs_inode;

typedef struct {
    uint8_t used;
    uint8_t ino;
} fs_handle;

typedef struct {
    uint32_t  magic;
    uint32_t  free_blocks;
    uint8_t   root_ino;
    uint8_t   open_count;
    uint8_t   mounted;
    uint8_t   pad;
    uint8_t   block_used[FS_MAX_BLOCKS];
    fs_handle handles[FS_MAX_OPEN];
} fs_super;

_Static_assert(sizeof(fs_dirent) == 17, "dirent size");
_Static_assert(sizeof(fs_inode) == INODE_SIZE, "inode size");
_Static_assert(sizeof(fs_super) <= INODE_OFF, "superblock fits");
_Static_assert(INODE_OFF + FS_MAX_INODES * INODE_SIZE <= DATA_OFF, "inode table fits");
_Static_assert(DATA_OFF + FS_MAX_BLOCKS * FS_BLOCK_SIZE == FS_IMAGE_SIZE, "layout fills image");

static fs_super *sb(void *image)
{
    return (fs_super *)image;
}

static fs_inode *ino_get(void *image, unsigned idx)
{
    return (fs_inode *)((unsigned char *)image + INODE_OFF + idx * INODE_SIZE);
}

static unsigned char *block_get(void *image, unsigned b)
{
    return (unsigned char *)image + DATA_OFF + b * FS_BLOCK_SIZE;
}

static int is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

/*
 * Split an absolute path into at most MAX_COMPS components below root.
 * Returns the component count, or a negative -FS_EINVAL code.
 */
static int parse_path(const char *path, char comps[][FS_MAX_NAME + 1])
{
    size_t total;
    size_t i = 0;
    int n = 0;

    if (path == NULL)
        return -FS_EINVAL;
    total = strlen(path);
    if (total == 0 || total > FS_MAX_PATH || path[0] != '/')
        return -FS_EINVAL;
    if (total == 1)
        return 0; /* the root itself */

    while (path[i] != '\0') {
        size_t start, len;
        size_t j;

        if (path[i] != '/')
            return -FS_EINVAL;
        i++;
        if (path[i] == '\0' || path[i] == '/')
            return -FS_EINVAL; /* trailing slash or empty component */
        if (n >= MAX_COMPS)
            return -FS_EINVAL;
        start = i;
        while (path[i] != '\0' && path[i] != '/') {
            if (!is_name_char(path[i]))
                return -FS_EINVAL;
            i++;
        }
        len = i - start;
        if (len < 1 || len > FS_MAX_NAME)
            return -FS_EINVAL;
        for (j = 0; j < len; j++)
            comps[n][j] = path[start + j];
        comps[n][len] = '\0';
        n++;
    }
    return n;
}

static int dirent_find(const fs_inode *d, const char *name)
{
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (d->dirents[i].name[0] != '\0' &&
            strcmp(d->dirents[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int dirent_count(const fs_inode *d)
{
    int i, n = 0;

    for (i = 0; i < FS_MAX_DIRENTS; i++)
        if (d->dirents[i].name[0] != '\0')
            n++;
    return n;
}

/*
 * Walk n components from the root. On success *out is the resulting inode.
 * -FS_ENOENT: a component is missing; -FS_ENOTDIR: a component is a file.
 * When final_must_be_dir is set, the resulting inode is checked too (it is
 * about to be used as a parent directory).
 */
static int walk(void *image, char comps[][FS_MAX_NAME + 1], int n,
                unsigned *out, const unsigned *stop_if_seen,
                int final_must_be_dir)
{
    fs_super *s = sb(image);
    unsigned cur = s->root_ino;
    int i;

    for (i = 0; i < n; i++) {
        fs_inode *d = ino_get(image, cur);
        int slot;

        if (stop_if_seen && cur == *stop_if_seen)
            return -FS_EINVAL;
        if (d->type == FS_FILE)
            return -FS_ENOTDIR;
        if (d->type != FS_DIR)
            return -FS_ENOENT;
        slot = dirent_find(d, comps[i]);
        if (slot < 0)
            return -FS_ENOENT;
        cur = d->dirents[slot].ino;
        /* The node just entered must be a directory if more descent
         * follows, or if the caller needs a parent directory. */
        if (i + 1 < n || final_must_be_dir) {
            fs_inode *nx = ino_get(image, cur);
            if (nx->type == FS_FILE)
                return -FS_ENOTDIR;
            if (nx->type != FS_DIR)
                return -FS_ENOENT;
        }
    }
    *out = cur;
    return 0;
}

/* Resolve a full parsed path; the root maps to n == 0. */
static int resolve(void *image, char comps[][FS_MAX_NAME + 1], int n,
                   unsigned *out)
{
    return walk(image, comps, n, out, NULL, 0);
}

static int alloc_inode(void *image, unsigned *out)
{
    unsigned i;

    for (i = 0; i < FS_MAX_INODES; i++) {
        fs_inode *p = ino_get(image, i);
        if (p->type == 0) {
            *out = i;
            return 0;
        }
    }
    return -FS_ENOSPC;
}

static int alloc_block(void *image, unsigned *out)
{
    fs_super *s = sb(image);
    unsigned b;

    for (b = 0; b < FS_MAX_BLOCKS; b++) {
        if (!s->block_used[b]) {
            s->block_used[b] = 1;
            s->free_blocks--;
            memset(block_get(image, b), 0, FS_BLOCK_SIZE);
            *out = b;
            return 0;
        }
    }
    return -FS_ENOSPC;
}

static void free_block_at(void *image, unsigned b)
{
    fs_super *s = sb(image);

    if (b < FS_MAX_BLOCKS && s->block_used[b]) {
        s->block_used[b] = 0;
        s->free_blocks++;
    }
}

static void inode_destroy(void *image, unsigned idx)
{
    fs_inode *p = ino_get(image, idx);
    int i;

    if (p->type == FS_FILE) {
        for (i = 0; i < FS_MAX_FILE_BLOCKS; i++) {
            if (p->blocks[i] != NO_BLOCK) {
                free_block_at(image, p->blocks[i]);
                p->blocks[i] = NO_BLOCK;
            }
        }
    }
    memset(p, 0, sizeof(*p));
}

static unsigned blocks_for(size_t size)
{
    return (unsigned)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

/* Make sure the file owns blocks covering every byte up to end. */
static int grow_to(void *image, fs_inode *p, size_t end)
{
    fs_super *s = sb(image);
    unsigned need = blocks_for(end);
    unsigned have = blocks_for(p->size);
    unsigned i;

    if (need > FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    if (need - have > (unsigned)s->free_blocks)
        return -FS_ENOSPC;
    for (i = have; i < need; i++) {
        unsigned b;
        int rc = alloc_block(image, &b);
        if (rc < 0) {
            /* Roll back anything taken by this call so block accounting
             * and the inode's block table are unchanged on failure. */
            unsigned j;
            for (j = have; j < i; j++) {
                free_block_at(image, p->blocks[j]);
                p->blocks[j] = NO_BLOCK;
            }
            return rc;
        }
        p->blocks[i] = (uint8_t)b;
    }
    return 0;
}

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    fs_super *s;
    fs_inode *root;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    memset(image, 0, FS_IMAGE_SIZE);
    s = sb(image);
    s->magic = FS_MAGIC;
    s->free_blocks = FS_MAX_BLOCKS;
    s->root_ino = 0;
    s->open_count = 0;
    s->mounted = 0;

    root = ino_get(image, 0);
    root->type = FS_DIR;
    root->size = 0;
    root->open_count = 0;
    root->unlinked = 0;
    memset(root->blocks, NO_BLOCK, sizeof(root->blocks));
    return 0;
}

int fs_mount(void *image, size_t len)
{
    fs_super *s;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    s = sb(image);
    if (s->magic != FS_MAGIC)
        return -FS_EINVAL;
    if (s->open_count != 0)
        return -FS_EBUSY;
    s->mounted = 1;
    return 0;
}

int fs_unmount(void *image)
{
    fs_super *s;

    if (image == NULL || sb(image)->magic != FS_MAGIC)
        return -FS_EINVAL;
    s = sb(image);
    if (s->open_count != 0)
        return -FS_EBUSY;
    s->mounted = 0;
    return 0;
}

/* Shared body for fs_mkdir / fs_create. */
static int make_entry(void *image, const char *path, int type)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int n = parse_path(path, comps);
    unsigned parent_ino, new_ino;
    fs_inode *parent, *node;
    int slot;

    if (n < 0)
        return n;
    if (n == 0)
        return -FS_EEXIST; /* the root already exists */

    {
        int rc = walk(image, comps, n - 1, &parent_ino, NULL, 1);
        if (rc < 0)
            return rc;
    }
    parent = ino_get(image, parent_ino);
    if (dirent_find(parent, comps[n - 1]) >= 0)
        return -FS_EEXIST;
    if (dirent_count(parent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    {
        int rc = alloc_inode(image, &new_ino);
        if (rc < 0)
            return rc;
    }

    node = ino_get(image, new_ino);
    memset(node, 0, sizeof(*node));
    node->type = (uint8_t)type;
    node->size = 0;
    node->open_count = 0;
    node->unlinked = 0;
    memset(node->blocks, NO_BLOCK, sizeof(node->blocks));

    for (slot = 0; slot < FS_MAX_DIRENTS; slot++) {
        if (parent->dirents[slot].name[0] == '\0')
            break;
    }
    parent->dirents[slot].ino = (uint8_t)new_ino;
    strcpy(parent->dirents[slot].name, comps[n - 1]);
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
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int n = parse_path(path, comps);
    unsigned parent_ino;
    fs_inode *parent, *node;
    int slot;

    if (n < 0)
        return n;
    if (n == 0)
        return -FS_EISDIR;

    {
        int rc = walk(image, comps, n - 1, &parent_ino, NULL, 1);
        if (rc < 0)
            return rc;
    }
    parent = ino_get(image, parent_ino);
    slot = dirent_find(parent, comps[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;
    {
        unsigned victim = parent->dirents[slot].ino;
        node = ino_get(image, victim);
        if (node->type == FS_DIR)
            return -FS_EISDIR;

        memset(&parent->dirents[slot], 0, sizeof(parent->dirents[slot]));
        node->unlinked = 1;
        if (node->open_count == 0)
            inode_destroy(image, victim);
    }
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int n = parse_path(path, comps);
    unsigned parent_ino, victim;
    fs_inode *parent, *node;
    int slot;

    if (n < 0)
        return n;
    if (n == 0)
        return -FS_EINVAL;

    {
        int rc = walk(image, comps, n - 1, &parent_ino, NULL, 1);
        if (rc < 0)
            return rc;
    }
    parent = ino_get(image, parent_ino);
    slot = dirent_find(parent, comps[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;
    victim = parent->dirents[slot].ino;
    node = ino_get(image, victim);
    if (node->type != FS_DIR)
        return -FS_ENOTDIR;
    if (dirent_count(node) != 0)
        return -FS_ENOTEMPTY;

    memset(&parent->dirents[slot], 0, sizeof(parent->dirents[slot]));
    inode_destroy(image, victim);
    return 0;
}

int fs_open(void *image, const char *path)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int n = parse_path(path, comps);
    fs_super *s = sb(image);
    unsigned ino;
    fs_inode *node;
    int fd;
    int rc;

    if (n < 0)
        return n;
    if (n == 0)
        return -FS_EISDIR;
    rc = resolve(image, comps, n, &ino);
    if (rc < 0)
        return rc;
    node = ino_get(image, ino);
    if (node->type == FS_DIR)
        return -FS_EISDIR;

    for (fd = 0; fd < FS_MAX_OPEN; fd++) {
        if (!s->handles[fd].used)
            break;
    }
    if (fd == FS_MAX_OPEN)
        return -FS_EMFILE;

    s->handles[fd].used = 1;
    s->handles[fd].ino = (uint8_t)ino;
    node->open_count++;
    s->open_count++;
    return fd;
}

int fs_close(void *image, int fd)
{
    fs_super *s = sb(image);
    unsigned ino;
    fs_inode *node;

    if (fd < 0 || fd >= FS_MAX_OPEN || !s->handles[fd].used)
        return -FS_EBADF;

    ino = s->handles[fd].ino;
    node = ino_get(image, ino);
    s->handles[fd].used = 0;
    s->handles[fd].ino = 0;
    node->open_count--;
    s->open_count--;
    if (node->open_count == 0 && node->unlinked)
        inode_destroy(image, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    fs_super *s = sb(image);
    fs_inode *p;
    unsigned char *dst = buf;
    size_t avail, total, i;

    if (fd < 0 || fd >= FS_MAX_OPEN || !s->handles[fd].used)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;

    p = ino_get(image, s->handles[fd].ino);
    if (off >= p->size)
        return 0;
    avail = p->size - off;
    total = len < avail ? len : avail;

    for (i = 0; i < total; i++) {
        size_t pos = off + i;
        unsigned bi = (unsigned)(pos / FS_BLOCK_SIZE);
        unsigned within = (unsigned)(pos % FS_BLOCK_SIZE);

        if (p->blocks[bi] == NO_BLOCK)
            dst[i] = 0; /* hole */
        else
            dst[i] = block_get(image, p->blocks[bi])[within];
    }
    return (long)total;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    fs_super *s = sb(image);
    fs_inode *p;
    const unsigned char *src = buf;
    size_t end, old_size, i;
    int rc;

    if (fd < 0 || fd >= FS_MAX_OPEN || !s->handles[fd].used)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (off > FS_MAX_FILE_BYTES || len > FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    end = off + len;
    p = ino_get(image, s->handles[fd].ino);
    old_size = p->size;

    rc = grow_to(image, p, end);
    if (rc < 0)
        return rc;

    /* Zero-fill any gap between the old end and the write offset. */
    if (off > old_size) {
        for (i = old_size; i < off; i++) {
            unsigned bi = (unsigned)(i / FS_BLOCK_SIZE);
            unsigned within = (unsigned)(i % FS_BLOCK_SIZE);
            block_get(image, p->blocks[bi])[within] = 0;
        }
    }

    for (i = 0; i < len; i++) {
        size_t pos = off + i;
        unsigned bi = (unsigned)(pos / FS_BLOCK_SIZE);
        unsigned within = (unsigned)(pos % FS_BLOCK_SIZE);
        block_get(image, p->blocks[bi])[within] = src[i];
    }

    if (end > p->size)
        p->size = (uint32_t)end;
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    fs_super *s = sb(image);
    fs_inode *p;
    unsigned have, need, i;
    int rc;

    if (fd < 0 || fd >= FS_MAX_OPEN || !s->handles[fd].used)
        return -FS_EBADF;
    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    p = ino_get(image, s->handles[fd].ino);
    have = blocks_for(p->size);
    need = blocks_for(size);

    if (need < have) {
        for (i = need; i < have; i++) {
            free_block_at(image, p->blocks[i]);
            p->blocks[i] = NO_BLOCK;
        }
    } else if (need > have) {
        if (need - have > (unsigned)s->free_blocks)
            return -FS_ENOSPC;
        for (i = have; i < need; i++) {
            unsigned b;
            rc = alloc_block(image, &b);
            if (rc < 0) {
                unsigned j;
                for (j = have; j < i; j++) {
                    free_block_at(image, p->blocks[j]);
                    p->blocks[j] = NO_BLOCK;
                }
                return rc;
            }
            p->blocks[i] = (uint8_t)b;
        }
        /* Extension is zero-filled: clear the gap in the shared old block. */
        for (i = p->size; i < size; i++) {
            unsigned bi = (unsigned)(i / FS_BLOCK_SIZE);
            unsigned within = (unsigned)(i % FS_BLOCK_SIZE);
            block_get(image, p->blocks[bi])[within] = 0;
        }
    }
    p->size = (uint32_t)size;
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    char ocomp[MAX_COMPS][FS_MAX_NAME + 1];
    char ncomp[MAX_COMPS][FS_MAX_NAME + 1];
    int on = parse_path(oldpath, ocomp);
    int nn;
    unsigned old_ino, dst_parent_ino;
    fs_inode *old_node, *dst_parent;
    int old_slot, new_slot;

    if (on < 0)
        return on;
    nn = parse_path(newpath, ncomp);
    if (nn < 0)
        return nn;
    if (on == 0 || nn == 0)
        return -FS_EINVAL;
    if (strcmp(oldpath, newpath) == 0) {
        unsigned dummy;
        int rc = resolve(image, ocomp, on, &dummy);
        return rc < 0 ? rc : 0;
    }

    {
        int rc = resolve(image, ocomp, on, &old_ino);
        if (rc < 0)
            return rc;
    }
    old_node = ino_get(image, old_ino);

    /* Refuse moving a directory into itself or one of its descendants. */
    {
        int rc = walk(image, ncomp, nn - 1, &dst_parent_ino,
                      old_node->type == FS_DIR ? &old_ino : NULL, 1);
        if (rc < 0)
            return rc;
    }
    dst_parent = ino_get(image, dst_parent_ino);
    if (dirent_find(dst_parent, ncomp[nn - 1]) >= 0)
        return -FS_EEXIST;
    if (dirent_count(dst_parent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    {
        unsigned src_parent_ino;
        fs_inode *src_parent;
        int rc = walk(image, ocomp, on - 1, &src_parent_ino, NULL, 1);
        if (rc < 0)
            return rc;
        src_parent = ino_get(image, src_parent_ino);
        old_slot = dirent_find(src_parent, ocomp[on - 1]);
        if (old_slot < 0)
            return -FS_ENOENT;

        for (new_slot = 0; new_slot < FS_MAX_DIRENTS; new_slot++) {
            if (dst_parent->dirents[new_slot].name[0] == '\0')
                break;
        }
        dst_parent->dirents[new_slot].ino = (uint8_t)old_ino;
        strcpy(dst_parent->dirents[new_slot].name, ncomp[nn - 1]);
        memset(&src_parent->dirents[old_slot], 0,
               sizeof(src_parent->dirents[old_slot]));
    }
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int n = parse_path(path, comps);
    unsigned ino;
    fs_inode *p;
    int rc;

    if (st == NULL)
        return -FS_EINVAL;
    if (n < 0)
        return n;
    rc = resolve(image, comps, n, &ino);
    if (rc < 0)
        return rc;
    p = ino_get(image, ino);
    st->type = p->type;
    st->size = p->type == FS_DIR ? 0 : p->size;
    return 0;
}

int fs_free_blocks(void *image)
{
    return (int)sb(image)->free_blocks;
}
