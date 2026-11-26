#include <string.h>
#include <stdint.h>

#include "fs.h"

/*
 * Image layout (all state, including the open-handle table, lives in the image):
 *
 *   0                : fs_super (magic, mount flag, bitmaps, handle table)
 *   SUPER_SIZE       : inode table, FS_MAX_INODES * sizeof(fs_inode)
 *   DATA_OFF         : FS_MAX_BLOCKS data blocks of FS_BLOCK_SIZE bytes
 *
 * Directories keep their entries inside their own inode (no data blocks, as the
 * header requires). Files keep up to FS_MAX_FILE_BLOCKS block pointers; a
 * BNONE pointer is a hole that reads back as zero.
 */

#define FS_MAGIC       0x4653494Du  /* "FSIM" */
#define FS_BNONE       0xFFFFu

#define SUPER_OFF      0u
#define SUPER_SIZE     64u
#define INODE_TABLE_OFF SUPER_SIZE
#define DATA_OFF       (INODE_TABLE_OFF + FS_MAX_INODES * sizeof(fs_inode))

typedef struct {
    uint16_t ino;
    uint8_t  used;
    uint8_t  pad;
} fs_handle;

typedef struct {
    uint32_t magic;
    uint32_t mounted;
    uint16_t free_blocks;
    uint16_t free_inodes;
    uint8_t  block_map[FS_MAX_BLOCKS / 8];
    uint8_t  inode_map[FS_MAX_INODES / 8];
    uint8_t  pad[6];
    fs_handle handles[FS_MAX_OPEN];
} fs_super;

typedef struct {
    char     name[FS_MAX_NAME + 1];
    uint16_t ino;
} fs_dirent;

typedef struct {
    uint8_t  type;       /* 0 = free, FS_FILE or FS_DIR */
    uint8_t  nlink;      /* directory entries referencing this inode */
    uint16_t refcount;   /* open handles on this inode */
    uint32_t size;
    uint16_t blocks[FS_MAX_FILE_BLOCKS];
    fs_dirent dirents[FS_MAX_DIRENTS];
} fs_inode;

_Static_assert(sizeof(fs_super) <= SUPER_SIZE, "superblock fits");
_Static_assert(sizeof(fs_inode) == 180, "inode size");
_Static_assert(DATA_OFF + (size_t)FS_MAX_BLOCKS * FS_BLOCK_SIZE <= FS_IMAGE_SIZE,
               "image layout fits");

/* ---------------- image access ---------------- */

static fs_super *S(void *img)
{
    return (fs_super *)((unsigned char *)img + SUPER_OFF);
}

static fs_inode *INO(void *img, int i)
{
    return ((fs_inode *)((unsigned char *)img + INODE_TABLE_OFF)) + i;
}

static unsigned char *BLK(void *img, int b)
{
    return (unsigned char *)img + DATA_OFF + (size_t)b * FS_BLOCK_SIZE;
}

static int check_ready(void *img)
{
    if (!img)
        return -FS_EINVAL;
    fs_super *s = S(img);
    if (s->magic != FS_MAGIC || !s->mounted)
        return -FS_EINVAL;
    return 0;
}

/* ---------------- bitmaps / allocation ---------------- */

static int balloc(void *img)
{
    fs_super *s = S(img);
    for (int i = 0; i < FS_MAX_BLOCKS; i++) {
        uint8_t bit = (uint8_t)(1u << (i & 7));
        if (!(s->block_map[i >> 3] & bit)) {
            s->block_map[i >> 3] |= bit;
            s->free_blocks--;
            memset(BLK(img, i), 0, FS_BLOCK_SIZE);
            return i;
        }
    }
    return -FS_ENOSPC;
}

static void bfree(void *img, int b)
{
    fs_super *s = S(img);
    uint8_t bit = (uint8_t)(1u << (b & 7));
    if (s->block_map[b >> 3] & bit) {
        s->block_map[b >> 3] &= (uint8_t)~bit;
        s->free_blocks++;
    }
}

static int ialloc(void *img)
{
    fs_super *s = S(img);
    for (int i = 0; i < FS_MAX_INODES; i++) {
        uint8_t bit = (uint8_t)(1u << (i & 7));
        if (!(s->inode_map[i >> 3] & bit)) {
            s->inode_map[i >> 3] |= bit;
            s->free_inodes--;
            memset(INO(img, i), 0, sizeof(fs_inode));
            return i;
        }
    }
    return -FS_ENOSPC;
}

static void destroy_inode(void *img, int i)
{
    fs_super *s = S(img);
    fs_inode *p = INO(img, i);

    if (p->type == FS_FILE) {
        for (int k = 0; k < FS_MAX_FILE_BLOCKS; k++) {
            if (p->blocks[k] != FS_BNONE)
                bfree(img, p->blocks[k]);
        }
    }
    memset(p, 0, sizeof(*p));
    s->inode_map[i >> 3] &= (uint8_t)~(1u << (i & 7));
    s->free_inodes++;
}

/* ---------------- path parsing and lookup ---------------- */

static int parse_path(const char *path,
                      char comps[][FS_MAX_NAME + 1], int *nout)
{
    if (!path)
        return -FS_EINVAL;
    size_t len = strlen(path);
    if (len == 0 || len > FS_MAX_PATH || path[0] != '/')
        return -FS_EINVAL;

    int n = 0;
    size_t i = 1;
    while (i < len) {
        size_t start = i;
        while (i < len && path[i] != '/')
            i++;
        size_t clen = i - start;
        if (clen == 0 || clen > FS_MAX_NAME)
            return -FS_EINVAL;  /* empty component or trailing slash */
        for (size_t k = start; k < i; k++) {
            char c = path[k];
            int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok)
                return -FS_EINVAL;
        }
        if (n >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL;
        memcpy(comps[n], path + start, clen);
        comps[n][clen] = '\0';
        n++;
        if (i < len)
            i++;  /* skip '/' */
    }
    *nout = n;
    return 0;
}

static int dir_find(const fs_inode *d, const char *name)
{
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        if (d->dirents[i].name[0] != '\0' &&
            strcmp(d->dirents[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int dir_free_slot(const fs_inode *d)
{
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        if (d->dirents[i].name[0] == '\0')
            return i;
    }
    return -1;
}

/* Walk comps[0..n-1] from the root; every non-final node must be a dir. */
static int walk_to(void *img, char comps[][FS_MAX_NAME + 1], int n,
                   int *ino_out)
{
    int cur = 0;
    for (int i = 0; i < n; i++) {
        fs_inode *d = INO(img, cur);
        int slot = dir_find(d, comps[i]);
        if (slot < 0)
            return -FS_ENOENT;
        int child = d->dirents[slot].ino;
        if (i + 1 < n && INO(img, child)->type != FS_DIR)
            return -FS_ENOTDIR;
        cur = child;
    }
    *ino_out = cur;
    return 0;
}

static int handle_ino(void *img, int fd, int *ino_out)
{
    fs_super *s = S(img);
    if (fd < 0 || fd >= FS_MAX_OPEN || !s->handles[fd].used)
        return -FS_EBADF;
    *ino_out = s->handles[fd].ino;
    return 0;
}

/* Zero [start, end) inside already-allocated blocks; holes stay holes. */
static void zero_gap(void *img, fs_inode *p, size_t start, size_t end)
{
    for (size_t pos = start; pos < end; pos++) {
        int bi = (int)(pos / FS_BLOCK_SIZE);
        if (p->blocks[bi] != FS_BNONE)
            BLK(img, p->blocks[bi])[pos % FS_BLOCK_SIZE] = 0;
    }
}

/* ---------------- public API ---------------- */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    if (!image || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    memset(image, 0, FS_IMAGE_SIZE);
    fs_super *s = S(image);
    s->magic = FS_MAGIC;
    s->mounted = 0;
    s->free_blocks = FS_MAX_BLOCKS;
    s->free_inodes = FS_MAX_INODES - 1;  /* inode 0 is the root */
    s->inode_map[0] = 1;

    fs_inode *root = INO(image, 0);
    root->type = FS_DIR;
    root->nlink = 1;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (!image || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    fs_super *s = S(image);
    if (s->magic != FS_MAGIC)
        return -FS_EINVAL;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (s->handles[i].used)
            return -FS_EBUSY;
    }
    s->mounted = 1;
    return 0;
}

int fs_unmount(void *image)
{
    if (!image)
        return -FS_EINVAL;
    fs_super *s = S(image);
    if (s->magic != FS_MAGIC || !s->mounted)
        return -FS_EINVAL;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (s->handles[i].used)
            return -FS_EBUSY;
    }
    s->mounted = 0;
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;
    if (n == 0)
        return -FS_EEXIST;  /* root already exists */

    int parent;
    rc = walk_to(image, comps, n - 1, &parent);
    if (rc)
        return rc;
    fs_inode *pdir = INO(image, parent);

    if (dir_find(pdir, comps[n - 1]) >= 0)
        return -FS_EEXIST;
    int slot = dir_free_slot(pdir);
    if (slot < 0)
        return -FS_ENOSPC;

    int ni = ialloc(image);  /* last failing step: nothing to roll back */
    if (ni < 0)
        return ni;

    fs_inode *np = INO(image, ni);
    np->type = FS_DIR;
    np->nlink = 1;
    strcpy(pdir->dirents[slot].name, comps[n - 1]);
    pdir->dirents[slot].ino = (uint16_t)ni;
    return 0;
}

int fs_create(void *image, const char *path)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;
    if (n == 0)
        return -FS_EEXIST;

    int parent;
    rc = walk_to(image, comps, n - 1, &parent);
    if (rc)
        return rc;
    fs_inode *pdir = INO(image, parent);

    if (dir_find(pdir, comps[n - 1]) >= 0)
        return -FS_EEXIST;
    int slot = dir_free_slot(pdir);
    if (slot < 0)
        return -FS_ENOSPC;

    int ni = ialloc(image);
    if (ni < 0)
        return ni;

    fs_inode *np = INO(image, ni);
    np->type = FS_FILE;
    np->nlink = 1;
    strcpy(pdir->dirents[slot].name, comps[n - 1]);
    pdir->dirents[slot].ino = (uint16_t)ni;
    return 0;
}

int fs_unlink(void *image, const char *path)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;
    if (n == 0)
        return -FS_EINVAL;

    int parent;
    rc = walk_to(image, comps, n - 1, &parent);
    if (rc)
        return rc;
    fs_inode *pdir = INO(image, parent);
    int slot = dir_find(pdir, comps[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;

    int ci = pdir->dirents[slot].ino;
    fs_inode *c = INO(image, ci);
    if (c->type != FS_FILE)
        return -FS_EISDIR;

    memset(&pdir->dirents[slot], 0, sizeof(fs_dirent));
    c->nlink--;
    if (c->refcount == 0)
        destroy_inode(image, ci);  /* open-but-unlinked inodes survive close */
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;
    if (n == 0)
        return -FS_EINVAL;

    int parent;
    rc = walk_to(image, comps, n - 1, &parent);
    if (rc)
        return rc;
    fs_inode *pdir = INO(image, parent);
    int slot = dir_find(pdir, comps[n - 1]);
    if (slot < 0)
        return -FS_ENOENT;

    int ci = pdir->dirents[slot].ino;
    fs_inode *c = INO(image, ci);
    if (c->type != FS_DIR)
        return -FS_ENOTDIR;
    if (dir_free_slot(c) < 0)
        return -FS_ENOTEMPTY;

    memset(&pdir->dirents[slot], 0, sizeof(fs_dirent));
    destroy_inode(image, ci);
    return 0;
}

int fs_open(void *image, const char *path)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;
    if (n == 0)
        return -FS_EISDIR;

    int ci;
    rc = walk_to(image, comps, n, &ci);
    if (rc)
        return rc;
    fs_inode *c = INO(image, ci);
    if (c->type != FS_FILE)
        return -FS_EISDIR;

    fs_super *s = S(image);
    int fd = -1;
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (!s->handles[i].used) {
            fd = i;
            break;
        }
    }
    if (fd < 0)
        return -FS_EMFILE;

    s->handles[fd].used = 1;
    s->handles[fd].ino = (uint16_t)ci;
    c->refcount++;
    return fd;
}

int fs_close(void *image, int fd)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    int ci;
    rc = handle_ino(image, fd, &ci);
    if (rc)
        return rc;

    fs_super *s = S(image);
    memset(&s->handles[fd], 0, sizeof(fs_handle));

    fs_inode *c = INO(image, ci);
    c->refcount--;
    if (c->refcount == 0 && c->nlink == 0)
        destroy_inode(image, ci);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    int rc = check_ready(image);
    if (rc)
        return rc;
    int ci;
    rc = handle_ino(image, fd, &ci);
    if (rc)
        return rc;
    if (len == 0)
        return 0;
    if (!buf)
        return -FS_EINVAL;

    fs_inode *p = INO(image, ci);
    if (off >= p->size)
        return 0;
    size_t cnt = (size_t)p->size - off;
    if (cnt > len)
        cnt = len;

    unsigned char *dst = buf;
    for (size_t k = 0; k < cnt; k++) {
        size_t pos = off + k;
        int bi = (int)(pos / FS_BLOCK_SIZE);
        if (p->blocks[bi] == FS_BNONE)
            dst[k] = 0;  /* hole */
        else
            dst[k] = BLK(image, p->blocks[bi])[pos % FS_BLOCK_SIZE];
    }
    return (long)cnt;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    int rc = check_ready(image);
    if (rc)
        return rc;
    int ci;
    rc = handle_ino(image, fd, &ci);
    if (rc)
        return rc;
    if (len == 0)
        return 0;
    if (!buf)
        return -FS_EINVAL;

    fs_inode *p = INO(image, ci);
    if (off > (size_t)FS_MAX_FILE_BYTES ||
        len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    size_t end = off + len;
    int need = (int)((end + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
    int to_alloc = 0;
    for (int i = 0; i < need; i++) {
        if (p->blocks[i] == FS_BNONE)
            to_alloc++;
    }
    if (to_alloc > S(image)->free_blocks)
        return -FS_ENOSPC;

    /* commit: allocate (each fresh block is zeroed), then mutate */
    for (int i = 0; i < need; i++) {
        if (p->blocks[i] == FS_BNONE)
            p->blocks[i] = (uint16_t)balloc(image);
    }
    if (off > p->size)
        zero_gap(image, p, p->size, off);

    const unsigned char *src = buf;
    for (size_t k = 0; k < len; k++) {
        size_t pos = off + k;
        int bi = (int)(pos / FS_BLOCK_SIZE);
        BLK(image, p->blocks[bi])[pos % FS_BLOCK_SIZE] = src[k];
    }
    if (end > p->size)
        p->size = (uint32_t)end;
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    int rc = check_ready(image);
    if (rc)
        return rc;
    int ci;
    rc = handle_ino(image, fd, &ci);
    if (rc)
        return rc;

    fs_inode *p = INO(image, ci);
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    int need = size ? (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE) : 0;
    int to_alloc = 0;
    for (int i = 0; i < need; i++) {
        if (p->blocks[i] == FS_BNONE)
            to_alloc++;
    }
    if (to_alloc > S(image)->free_blocks)
        return -FS_ENOSPC;

    for (int i = 0; i < need; i++) {
        if (p->blocks[i] == FS_BNONE)
            p->blocks[i] = (uint16_t)balloc(image);
    }
    if (size > p->size)
        zero_gap(image, p, p->size, size);
    for (int i = need; i < FS_MAX_FILE_BLOCKS; i++) {
        if (p->blocks[i] != FS_BNONE) {
            bfree(image, p->blocks[i]);
            p->blocks[i] = FS_BNONE;
        }
    }
    p->size = (uint32_t)size;
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    int rc = check_ready(image);
    if (rc)
        return rc;

    char ocomps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    char ncomps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int on, nn;
    rc = parse_path(oldpath, ocomps, &on);
    if (rc)
        return rc;
    rc = parse_path(newpath, ncomps, &nn);
    if (rc)
        return rc;
    if (on == 0 || nn == 0)
        return -FS_EINVAL;

    int oparent;
    rc = walk_to(image, ocomps, on - 1, &oparent);
    if (rc)
        return rc;
    fs_inode *odir = INO(image, oparent);
    int oslot = dir_find(odir, ocomps[on - 1]);
    if (oslot < 0)
        return -FS_ENOENT;
    int oino = odir->dirents[oslot].ino;

    int nparent;
    rc = walk_to(image, ncomps, nn - 1, &nparent);
    if (rc)
        return rc;
    fs_inode *ndir = INO(image, nparent);
    int nslot = dir_find(ndir, ncomps[nn - 1]);

    if (nslot >= 0) {
        if (ndir->dirents[nslot].ino == oino)
            return 0;  /* same name, same inode: no-op */
        return -FS_EEXIST;
    }
    int free_slot = dir_free_slot(ndir);
    if (free_slot < 0)
        return -FS_ENOSPC;

    memcpy(&ndir->dirents[free_slot], &odir->dirents[oslot],
           sizeof(fs_dirent));
    strcpy(ndir->dirents[free_slot].name, ncomps[nn - 1]);
    memset(&odir->dirents[oslot], 0, sizeof(fs_dirent));
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    int rc = check_ready(image);
    if (rc)
        return rc;
    if (!st)
        return -FS_EINVAL;

    char comps[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
    int n;
    rc = parse_path(path, comps, &n);
    if (rc)
        return rc;

    int ci;
    rc = walk_to(image, comps, n, &ci);
    if (rc)
        return rc;

    fs_inode *p = INO(image, ci);
    st->type = p->type;
    st->size = (p->type == FS_DIR) ? 0u : (size_t)p->size;
    return 0;
}

int fs_free_blocks(void *image)
{
    if (!image || S(image)->magic != FS_MAGIC)
        return -FS_EINVAL;
    return S(image)->free_blocks;
}
