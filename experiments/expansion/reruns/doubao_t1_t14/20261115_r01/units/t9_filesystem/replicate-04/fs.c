#include "fs.h"

#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Image layout (all state lives in the caller-provided image)        */
/* ------------------------------------------------------------------ */

#define IMG_MAGIC   0x46535449u /* "TISF" little-endian */
#define IMG_VERSION 1u
#define BLOCK_FREE  0xFFFFu
#define INODE_FREE  0xFFFFu
#define INODE_ROOT  0u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint16_t inode_used[FS_MAX_INODES];
    uint16_t block_used[FS_MAX_BLOCKS];
    uint16_t open_inode[FS_MAX_OPEN]; /* session state; rebuilt on mount */
    uint16_t pad;
} fs_super;

typedef struct {
    uint16_t used;
    uint16_t type;                  /* FS_FILE / FS_DIR */
    uint16_t parent;                /* inode index, INODE_FREE for root */
    uint16_t nlink;                 /* 1 while named, 0 once unlinked   */
    uint16_t blocks[FS_MAX_FILE_BLOCKS];
    uint32_t size;
} fs_inode;

typedef struct {
    uint16_t inode;
    char name[FS_MAX_NAME + 1];
} fs_dirent;

/* Fixed offsets inside the 8192-byte image.
 * super   : [0,    256)   (sizeof(fs_super) == 186)
 * inodes  : [256,  1536)  16 * sizeof(fs_inode) == 16 * 76 = 1216
 * dirents : [1536, 3328)  96 * sizeof(fs_dirent) == 96 * 18 = 1728
 * blocks  : [3328, 7424)  64 * 64 = 4096; 768 bytes of slack remain. */
#define OFF_SUPER   0u
#define OFF_INODES  256u
#define OFF_DIRENTS 1536u
#define OFF_BLOCKS  3328u

#define SUPER(img)   ((fs_super *)((unsigned char *)(img) + OFF_SUPER))
#define INODE(img,i) (&((fs_inode *)((unsigned char *)(img) + OFF_INODES))[i])
#define DIRENT(img,i) (&((fs_dirent *)((unsigned char *)(img) + OFF_DIRENTS))[i])
#define BLOCKP(img,b) ((unsigned char *)(img) + OFF_BLOCKS + (b)*FS_BLOCK_SIZE)

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static int is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

/*
 * Validate an absolute path and split it into at most FS_MAX_DEPTH-1 name
 * components (root is depth 1). Returns the component count, or a negative
 * -FS_EINVAL. Writes component start offsets into `starts` and their lengths
 * into `lens`. Path length (including NUL) must be <= FS_MAX_PATH.
 */
static int parse_path(const char *path, const char **starts, size_t *lens)
{
    size_t plen, i = 0;
    int ncomp = 0;

    if (path == NULL)
        return -FS_EINVAL;

    plen = strlen(path);
    if (plen == 0 || plen >= FS_MAX_PATH)
        return -FS_EINVAL;
    if (path[0] != '/')
        return -FS_EINVAL;
    if (plen == 1)
        return 0; /* root only */

    i = 1;
    for (;;) {
        size_t start = i, len;
        if (ncomp >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL; /* too deep */
        while (i < plen && path[i] != '/')
            i++;
        len = i - start;
        if (len == 0 || len > FS_MAX_NAME)
            return -FS_EINVAL;
        for (size_t k = start; k < start + len; k++)
            if (!is_name_char(path[k]))
                return -FS_EINVAL;
        starts[ncomp] = path + start;
        lens[ncomp] = len;
        ncomp++;
        if (i == plen)
            break;
        /* another slash: a component must follow, so no trailing slash */
        i++;
        if (i == plen)
            return -FS_EINVAL;
    }
    return ncomp;
}

static int name_eq(const fs_dirent *d, const char *name, size_t len)
{
    return strncmp(d->name, name, len) == 0 && d->name[len] == '\0';
}

/* Look up `name` in directory inode `dir`; returns dirent slot or -FS_ENOENT. */
static int dir_find(void *img, uint16_t dir, const char *name, size_t len)
{
    for (int s = 0; s < FS_MAX_INODES * FS_MAX_DIRENTS; s++) {
        fs_dirent *d = DIRENT(img, s);
        if (d->inode != INODE_FREE &&
            INODE(img, d->inode)->parent == dir &&
            name_eq(d, name, len))
            return s;
    }
    return -FS_ENOENT;
}

/*
 * Resolve a parsed path. On success returns 0 and stores the final inode index
 * in *out. A non-final component that is a file gives -FS_ENOTDIR; a missing
 * component gives -FS_ENOENT.
 */
static int resolve(void *img, const char **starts, size_t *lens, int ncomp,
                   uint16_t *out)
{
    uint16_t cur = INODE_ROOT;
    for (int i = 0; i < ncomp; i++) {
        fs_inode *in = INODE(img, cur);
        int slot;
        if (in->type != FS_DIR)
            return -FS_ENOTDIR;
        slot = dir_find(img, cur, starts[i], lens[i]);
        if (slot < 0)
            return -FS_ENOENT;
        cur = DIRENT(img, slot)->inode;
    }
    *out = cur;
    return 0;
}

/* Count directory entries of directory inode `dir`. */
static int dir_count(void *img, uint16_t dir)
{
    int n = 0;
    for (int s = 0; s < FS_MAX_INODES * FS_MAX_DIRENTS; s++) {
        fs_dirent *d = DIRENT(img, s);
        if (d->inode != INODE_FREE && INODE(img, d->inode)->parent == dir)
            n++;
    }
    return n;
}

static int alloc_inode(void *img)
{
    fs_super *sb = SUPER(img);
    for (int i = 0; i < FS_MAX_INODES; i++)
        if (!sb->inode_used[i]) {
            sb->inode_used[i] = 1;
            return i;
        }
    return -FS_ENOSPC;
}

static int alloc_block(void *img)
{
    fs_super *sb = SUPER(img);
    for (int b = 0; b < FS_MAX_BLOCKS; b++)
        if (!sb->block_used[b]) {
            sb->block_used[b] = 1;
            return b;
        }
    return -FS_ENOSPC;
}

static int open_count(void *img)
{
    fs_super *sb = SUPER(img);
    int n = 0;
    for (int h = 0; h < FS_MAX_OPEN; h++)
        if (sb->open_inode[h] != INODE_FREE)
            n++;
    return n;
}

/* Blocks required to hold `size` bytes (0 for an empty file). */
static size_t blocks_for(size_t size)
{
    return size == 0 ? 0 : (size - 1) / FS_BLOCK_SIZE + 1;
}

/*
 * Free every data block of an inode and clear its block list.
 */
static void release_inode_blocks(void *img, fs_inode *in)
{
    fs_super *sb = SUPER(img);
    for (int k = 0; k < FS_MAX_FILE_BLOCKS; k++) {
        if (in->blocks[k] != BLOCK_FREE) {
            sb->block_used[in->blocks[k]] = 0;
            in->blocks[k] = BLOCK_FREE;
        }
    }
}

/*
 * Drop an inode whose name has been removed once no handle references it.
 * Frees blocks (files only have any) and the inode itself.
 */
static void maybe_destroy_inode(void *img, uint16_t idx)
{
    fs_super *sb = SUPER(img);
    fs_inode *in = INODE(img, idx);

    if (in->nlink != 0)
        return;
    for (int h = 0; h < FS_MAX_OPEN; h++)
        if (sb->open_inode[h] == idx)
            return;
    release_inode_blocks(img, in);
    in->used = 0;
    in->type = 0;
    in->parent = INODE_FREE;
    in->size = 0;
    sb->inode_used[idx] = 0;
}

/* Number of free blocks among those already allocated to the file. */
static int file_free_block_slots(const fs_inode *in)
{
    int n = 0;
    for (int k = 0; k < FS_MAX_FILE_BLOCKS; k++)
        if (in->blocks[k] == BLOCK_FREE)
            n++;
    return n;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    fs_super *sb;
    fs_inode *root;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    memset(image, 0, FS_IMAGE_SIZE);
    sb = SUPER(image);
    sb->magic = IMG_MAGIC;
    sb->version = IMG_VERSION;
    for (int h = 0; h < FS_MAX_OPEN; h++)
        sb->open_inode[h] = INODE_FREE;

    sb->inode_used[INODE_ROOT] = 1;
    root = INODE(image, INODE_ROOT);
    root->used = 1;
    root->type = FS_DIR;
    root->parent = INODE_FREE;
    root->nlink = 1;
    root->size = 0;
    for (int k = 0; k < FS_MAX_FILE_BLOCKS; k++)
        root->blocks[k] = BLOCK_FREE;

    /* Dirent slots use INODE_FREE as their free sentinel. */
    for (int s = 0; s < FS_MAX_INODES * FS_MAX_DIRENTS; s++)
        DIRENT(image, s)->inode = INODE_FREE;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    fs_super *sb;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC || sb->version != IMG_VERSION)
        return -FS_EINVAL;
    /* No handle may be open at mount time. */
    for (int h = 0; h < FS_MAX_OPEN; h++)
        if (sb->open_inode[h] != INODE_FREE)
            return -FS_EBUSY;
    for (int h = 0; h < FS_MAX_OPEN; h++)
        sb->open_inode[h] = INODE_FREE;
    return 0;
}

int fs_unmount(void *image)
{
    fs_super *sb;

    if (image == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC || sb->version != IMG_VERSION)
        return -FS_EINVAL;
    if (open_count(image) != 0)
        return -FS_EBUSY;
    return 0;
}

/*
 * Create a file or directory at `path`. All validation happens before any
 * state change so failures leave the file system untouched.
 */
static int fs_create_entry(void *image, const char *path, int type)
{
    const char *starts[FS_MAX_DEPTH];
    size_t lens[FS_MAX_DEPTH];
    const char *last_name;
    size_t last_len;
    int ncomp, slot, new_idx, parent_dirents;
    uint16_t parent;
    fs_inode *parent_in, *new_in;
    fs_super *sb = SUPER(image);

    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;

    ncomp = parse_path(path, starts, lens);
    if (ncomp <= 0)
        return ncomp < 0 ? ncomp : -FS_EINVAL; /* root cannot be created */

    last_name = starts[ncomp - 1];
    last_len = lens[ncomp - 1];

    /* Resolve the parent path (all components except the last). */
    {
        uint16_t pin;
        int rc = resolve(image, starts, lens, ncomp - 1, &pin);
        if (rc < 0)
            return rc;
        parent = pin;
    }
    parent_in = INODE(image, parent);
    if (parent_in->type != FS_DIR)
        return -FS_ENOTDIR;

    slot = dir_find(image, parent, last_name, last_len);
    if (slot >= 0)
        return -FS_EEXIST;

    parent_dirents = dir_count(image, parent);
    if (parent_dirents >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;

    new_idx = alloc_inode(image);
    if (new_idx < 0)
        return new_idx;

    /* All validation passed; alloc_inode already marked the inode used. */
    new_in = INODE(image, new_idx);
    new_in->used = 1;
    new_in->type = (uint16_t)type;
    new_in->parent = parent;
    new_in->nlink = 1;
    new_in->size = 0;
    for (int k = 0; k < FS_MAX_FILE_BLOCKS; k++)
        new_in->blocks[k] = BLOCK_FREE;

    /* Find a free dirent slot (table is sized for every inode being a child). */
    for (int s = 0; s < FS_MAX_INODES * FS_MAX_DIRENTS; s++) {
        fs_dirent *d = DIRENT(image, s);
        if (d->inode == INODE_FREE) {
            d->inode = (uint16_t)new_idx;
            memcpy(d->name, last_name, last_len);
            d->name[last_len] = '\0';
            break;
        }
    }
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return fs_create_entry(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return fs_create_entry(image, path, FS_FILE);
}

/*
 * Remove the name at `path`. `want_dir` selects unlink (file) vs rmdir (empty
 * directory). The inode itself survives while open handles remain.
 */
static int fs_remove_entry(void *image, const char *path, int want_dir)
{
    const char *starts[FS_MAX_DEPTH];
    size_t lens[FS_MAX_DEPTH];
    int ncomp, slot;
    uint16_t idx;
    fs_inode *in;
    fs_dirent *d;

    if (SUPER(image)->magic != IMG_MAGIC)
        return -FS_EINVAL;

    ncomp = parse_path(path, starts, lens);
    if (ncomp <= 0)
        return ncomp < 0 ? ncomp : -FS_EINVAL;

    {
        int rc = resolve(image, starts, lens, ncomp, &idx);
        if (rc < 0)
            return rc;
    }
    in = INODE(image, idx);

    if (want_dir) {
        if (in->type != FS_DIR)
            return -FS_EISDIR;
        if (dir_count(image, idx) != 0)
            return -FS_ENOTEMPTY;
    } else {
        if (in->type == FS_DIR)
            return -FS_EISDIR;
    }

    slot = dir_find(image, in->parent,
                    starts[ncomp - 1], lens[ncomp - 1]);
    /* resolve() guarantees the entry exists; keep defensive handling. */
    if (slot < 0)
        return -FS_ENOENT;
    d = DIRENT(image, slot);

    /* Commit: detach name, then possibly reap the inode. */
    d->inode = INODE_FREE;
    d->name[0] = '\0';
    in->nlink = 0;
    maybe_destroy_inode(image, idx);
    return 0;
}

int fs_unlink(void *image, const char *path)
{
    return fs_remove_entry(image, path, 0);
}

int fs_rmdir(void *image, const char *path)
{
    return fs_remove_entry(image, path, 1);
}

int fs_open(void *image, const char *path)
{
    const char *starts[FS_MAX_DEPTH];
    size_t lens[FS_MAX_DEPTH];
    int ncomp, h;
    uint16_t idx;
    fs_super *sb = SUPER(image);
    fs_inode *in;

    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;

    ncomp = parse_path(path, starts, lens);
    if (ncomp <= 0)
        return ncomp < 0 ? ncomp : -FS_EINVAL;

    {
        int rc = resolve(image, starts, lens, ncomp, &idx);
        if (rc < 0)
            return rc;
    }
    in = INODE(image, idx);
    if (in->type == FS_DIR)
        return -FS_EISDIR;

    for (h = 0; h < FS_MAX_OPEN; h++)
        if (sb->open_inode[h] == INODE_FREE)
            break;
    if (h == FS_MAX_OPEN)
        return -FS_EMFILE;

    sb->open_inode[h] = idx;
    return h;
}

int fs_close(void *image, int fd)
{
    fs_super *sb;
    uint16_t idx;

    if (image == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;
    if (fd < 0 || fd >= FS_MAX_OPEN || sb->open_inode[fd] == INODE_FREE)
        return -FS_EBADF;

    idx = sb->open_inode[fd];
    sb->open_inode[fd] = INODE_FREE;
    /* Last close on an unlinked file reaps the inode and its blocks. */
    maybe_destroy_inode(image, idx);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    fs_super *sb;
    fs_inode *in;
    unsigned char *dst;
    size_t avail, n, pos = 0;

    if (image == NULL || buf == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;
    if (fd < 0 || fd >= FS_MAX_OPEN || sb->open_inode[fd] == INODE_FREE)
        return -FS_EBADF;

    in = INODE(image, sb->open_inode[fd]);
    if (len == 0)
        return 0;
    if (off >= in->size)
        return 0;

    avail = in->size - off;
    n = len < avail ? len : avail;
    dst = (unsigned char *)buf;

    while (pos < n) {
        size_t logical = off + pos;
        size_t k = logical / FS_BLOCK_SIZE;
        size_t boff = logical % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - boff;
        if (chunk > n - pos)
            chunk = n - pos;
        if (in->blocks[k] == BLOCK_FREE) {
            /* Hole: bytes that were never written read as zero. */
            memset(dst + pos, 0, chunk);
        } else {
            memcpy(dst + pos, BLOCKP(image, in->blocks[k]) + boff, chunk);
        }
        pos += chunk;
    }
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    fs_super *sb;
    fs_inode *in;
    const unsigned char *src;
    size_t new_size, old_blocks, need_blocks, to_alloc, free_global, pos = 0;

    if (image == NULL || buf == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;
    if (fd < 0 || fd >= FS_MAX_OPEN || sb->open_inode[fd] == INODE_FREE)
        return -FS_EBADF;
    if (len == 0)
        return 0;

    in = INODE(image, sb->open_inode[fd]);

    /* Bounds checks, all before mutating anything. */
    if (off > FS_MAX_FILE_BYTES || len > FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;
    new_size = off + len;
    if (new_size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    old_blocks = blocks_for(in->size);
    need_blocks = blocks_for(new_size);
    if (need_blocks > FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    to_alloc = need_blocks > old_blocks ? need_blocks - old_blocks : 0;

    /* Free slots inside the file's block list and free global blocks. */
    if ((size_t)file_free_block_slots(in) < to_alloc)
        return -FS_ENOSPC;
    free_global = 0;
    for (int b = 0; b < FS_MAX_BLOCKS; b++)
        if (!sb->block_used[b])
            free_global++;
    if (free_global < to_alloc)
        return -FS_ENOSPC;

    /* Zero-fill the gap between the old end and the write offset (holes). */
    if (off > in->size) {
        size_t gap = off - in->size;
        size_t g = 0;
        while (g < gap) {
            size_t logical = in->size + g;
            size_t k = logical / FS_BLOCK_SIZE;
            size_t boff = logical % FS_BLOCK_SIZE;
            size_t chunk = FS_BLOCK_SIZE - boff;
            if (chunk > gap - g)
                chunk = gap - g;
            if (in->blocks[k] == BLOCK_FREE) {
                int b = alloc_block(image);
                if (b < 0)
                    return b; /* cannot happen: counts were checked */
                in->blocks[k] = (uint16_t)b;
                memset(BLOCKP(image, b), 0, FS_BLOCK_SIZE);
            }
            memset(BLOCKP(image, in->blocks[k]) + boff, 0, chunk);
            g += chunk;
        }
    }

    /* Allocate any brand-new blocks the write extends into. */
    for (size_t k = old_blocks; k < need_blocks; k++) {
        if (in->blocks[k] == BLOCK_FREE) {
            int b = alloc_block(image);
            if (b < 0)
                return b;
            in->blocks[k] = (uint16_t)b;
            memset(BLOCKP(image, b), 0, FS_BLOCK_SIZE);
        }
    }

    /* Copy the payload. */
    src = (const unsigned char *)buf;
    while (pos < len) {
        size_t logical = off + pos;
        size_t k = logical / FS_BLOCK_SIZE;
        size_t boff = logical % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - boff;
        if (chunk > len - pos)
            chunk = len - pos;
        memcpy(BLOCKP(image, in->blocks[k]) + boff, src + pos, chunk);
        pos += chunk;
    }

    if (new_size > in->size)
        in->size = (uint32_t)new_size;
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    fs_super *sb;
    fs_inode *in;
    size_t old_blocks, new_blocks;

    if (image == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC)
        return -FS_EINVAL;
    if (fd < 0 || fd >= FS_MAX_OPEN || sb->open_inode[fd] == INODE_FREE)
        return -FS_EBADF;
    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    in = INODE(image, sb->open_inode[fd]);
    old_blocks = blocks_for(in->size);
    new_blocks = blocks_for(size);

    if (size < in->size) {
        /* Shrink: release whole blocks the new size no longer covers. */
        for (size_t k = new_blocks; k < old_blocks; k++) {
            if (in->blocks[k] != BLOCK_FREE) {
                sb->block_used[in->blocks[k]] = 0;
                in->blocks[k] = BLOCK_FREE;
            }
        }
        in->size = (uint32_t)size;
    } else if (size > in->size) {
        size_t to_alloc = new_blocks > old_blocks ? new_blocks - old_blocks : 0;
        size_t free_global = 0;
        for (int b = 0; b < FS_MAX_BLOCKS; b++)
            if (!sb->block_used[b])
                free_global++;
        if (free_global < to_alloc ||
            (size_t)file_free_block_slots(in) < to_alloc)
            return -FS_ENOSPC;

        for (size_t k = old_blocks; k < new_blocks; k++) {
            int b;
            if (in->blocks[k] != BLOCK_FREE)
                continue;
            b = alloc_block(image);
            if (b < 0)
                return b;
            in->blocks[k] = (uint16_t)b;
            memset(BLOCKP(image, b), 0, FS_BLOCK_SIZE);
        }
        /* Zero the extension region inside the (possibly partial) last block. */
        for (size_t logical = in->size; logical < size; ) {
            size_t k = logical / FS_BLOCK_SIZE;
            size_t boff = logical % FS_BLOCK_SIZE;
            size_t chunk = FS_BLOCK_SIZE - boff;
            if (chunk > size - logical)
                chunk = size - logical;
            memset(BLOCKP(image, in->blocks[k]) + boff, 0, chunk);
            logical += chunk;
        }
        in->size = (uint32_t)size;
    }
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    const char *ostarts[FS_MAX_DEPTH], *nstarts[FS_MAX_DEPTH];
    size_t olens[FS_MAX_DEPTH], nlens[FS_MAX_DEPTH];
    int oncomp, nncomp, slot, dslot;
    uint16_t oidx, ndir;
    fs_inode *oin, *ndir_in;
    fs_dirent *d;

    if (SUPER(image)->magic != IMG_MAGIC)
        return -FS_EINVAL;

    oncomp = parse_path(oldpath, ostarts, olens);
    if (oncomp <= 0)
        return oncomp < 0 ? oncomp : -FS_EINVAL;
    nncomp = parse_path(newpath, nstarts, nlens);
    if (nncomp <= 0)
        return nncomp < 0 ? nncomp : -FS_EINVAL;

    {
        int rc = resolve(image, ostarts, olens, oncomp, &oidx);
        if (rc < 0)
            return rc;
    }
    oin = INODE(image, oidx);

    /* Resolve the destination parent directory. */
    {
        int rc = resolve(image, nstarts, nlens, nncomp - 1, &ndir);
        if (rc < 0)
            return rc;
    }
    ndir_in = INODE(image, ndir);
    if (ndir_in->type != FS_DIR)
        return -FS_ENOTDIR;

    slot = dir_find(image, ndir, nstarts[nncomp - 1], nlens[nncomp - 1]);
    if (slot >= 0 && DIRENT(image, slot)->inode == oidx) {
        /* Renaming onto the very same entry is a no-op success. */
        return 0;
    }
    if (slot >= 0) {
        fs_inode *existing = INODE(image, DIRENT(image, slot)->inode);
        if (existing->type != oin->type)
            return -FS_EEXIST;
        if (oin->type == FS_DIR) {
            /* Replacing a non-empty directory is not allowed. */
            if (dir_count(image, DIRENT(image, slot)->inode) != 0)
                return -FS_ENOTEMPTY;
        }
    } else {
        if (dir_count(image, ndir) >= FS_MAX_DIRENTS)
            return -FS_ENOSPC;
    }

    /* Moving a directory into itself or one of its descendants is invalid. */
    if (oin->type == FS_DIR) {
        uint16_t cur = ndir;
        while (cur != INODE_FREE) {
            if (cur == oidx)
                return -FS_EINVAL;
            cur = INODE(image, cur)->parent;
        }
    }

    /* Commit. */
    if (slot >= 0) {
        uint16_t victim = DIRENT(image, slot)->inode;
        DIRENT(image, slot)->inode = INODE_FREE;
        DIRENT(image, slot)->name[0] = '\0';
        INODE(image, victim)->nlink = 0;
        maybe_destroy_inode(image, victim);
    }

    dslot = dir_find(image, oin->parent, ostarts[oncomp - 1], olens[oncomp - 1]);
    if (dslot < 0)
        return -FS_ENOENT;
    d = DIRENT(image, dslot);
    d->inode = INODE_FREE;
    d->name[0] = '\0';

    for (int s = 0; s < FS_MAX_INODES * FS_MAX_DIRENTS; s++) {
        fs_dirent *t = DIRENT(image, s);
        if (t->inode == INODE_FREE) {
            t->inode = oidx;
            memcpy(t->name, nstarts[nncomp - 1], nlens[nncomp - 1]);
            t->name[nlens[nncomp - 1]] = '\0';
            break;
        }
    }
    oin->parent = ndir;
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    const char *starts[FS_MAX_DEPTH];
    size_t lens[FS_MAX_DEPTH];
    int ncomp;
    uint16_t idx;
    fs_inode *in;

    if (image == NULL || st == NULL)
        return -FS_EINVAL;
    if (SUPER(image)->magic != IMG_MAGIC)
        return -FS_EINVAL;

    ncomp = parse_path(path, starts, lens);
    if (ncomp < 0)
        return ncomp;

    {
        int rc = resolve(image, starts, lens, ncomp, &idx);
        if (rc < 0)
            return rc;
    }
    in = INODE(image, idx);
    st->type = in->type;
    st->size = in->type == FS_DIR ? 0 : (size_t)in->size;
    return 0;
}

int fs_free_blocks(void *image)
{
    fs_super *sb;
    int n = 0;

    if (image == NULL)
        return -FS_EINVAL;
    sb = SUPER(image);
    if (sb->magic != IMG_MAGIC || sb->version != IMG_VERSION)
        return -FS_EINVAL;
    for (int b = 0; b < FS_MAX_BLOCKS; b++)
        if (!sb->block_used[b])
            n++;
    return n;
}
