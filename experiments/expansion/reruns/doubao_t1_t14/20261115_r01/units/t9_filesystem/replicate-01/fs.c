/*
 * Tiny in-memory file system. All file-system state lives inside the
 * caller-provided image; the open-handle table is session state kept in the
 * image's superblock and rebuilt on every mount. No allocation, threads,
 * signals or I/O.
 *
 * Image layout (native byte order; an image is only ever used in-process):
 *
 *   superblock              struct fs_super
 *   inode table             FS_MAX_INODES x struct fs_inode
 *   directory entry table   FS_MAX_INODES * FS_MAX_DIRENTS x struct fs_dirent
 *   block bitmap            FS_MAX_BLOCKS bytes, 1 = allocated
 *   data blocks             FS_MAX_BLOCKS x FS_BLOCK_SIZE bytes
 *
 * Every directory (root included) owns a fixed run of FS_MAX_DIRENTS dirent
 * slots (directory d uses dirents[d * FS_MAX_DIRENTS .. +5]), so directories
 * need no data blocks. File data is addressed through a direct block table in
 * the inode. A live file of size s always owns exactly ceil(s / BLOCK) data
 * blocks ("storage is allocated ... for every block the size covers"); blocks
 * are handed out zero-filled, so unwritten bytes (holes and extended tails)
 * read back as zero.
 */

#include "fs.h"

#include <string.h>
#include <stdint.h>

#define FS_MAGIC   0x46534931u /* "FSI1" */
#define NONE       (-1)        /* free inode / dirent / block slot */
#define ROOT_INO   0
#define NAME_BUF   (FS_MAX_NAME + 1)
#define MAX_COMP   (FS_MAX_DEPTH - 1) /* name components below the root */

struct fs_super {
    uint32_t magic;
    int mounted;
    int free_blocks;            /* free data blocks */
    int free_inodes;            /* free inode slots (root is never free) */
    int handles[FS_MAX_OPEN];   /* session state: inode per open handle */
};

/* Kept compact: block indices 0..FS_MAX_BLOCKS-1 and NONE fit in int8_t. */
struct fs_inode {
    int8_t type;                /* 0 = free, FS_FILE or FS_DIR */
    int8_t nlink;               /* directory names referencing this inode */
    int8_t opens;               /* open handles on this inode */
    size_t size;                /* file bytes; always 0 for directories */
    int8_t blocks[FS_MAX_FILE_BLOCKS]; /* data block indices, NONE if free */
};

struct fs_dirent {
    int ino;                    /* NONE = empty slot */
    char name[NAME_BUF];        /* NUL-terminated, 1..FS_MAX_NAME chars */
};

/* The whole layout must fit the caller-provided image. */
_Static_assert(sizeof(struct fs_super) +
                   FS_MAX_INODES * sizeof(struct fs_inode) +
                   FS_MAX_INODES * FS_MAX_DIRENTS * sizeof(struct fs_dirent) +
                   FS_MAX_BLOCKS +
                   (size_t)FS_MAX_BLOCKS * FS_BLOCK_SIZE <= FS_IMAGE_SIZE,
               "file system layout exceeds FS_IMAGE_SIZE");

/* ----------------------------------------------------------------------- */
/* Layout helpers                                                          */
/* ----------------------------------------------------------------------- */

static struct fs_super *sb_of(void *image)
{
    return (struct fs_super *)image;
}

static struct fs_inode *inode_table(void *image)
{
    return (struct fs_inode *)((unsigned char *)image +
                               sizeof(struct fs_super));
}

static struct fs_dirent *dirent_table(void *image)
{
    return (struct fs_dirent *)(inode_table(image) + FS_MAX_INODES);
}

static unsigned char *block_bitmap(void *image)
{
    return (unsigned char *)(dirent_table(image) +
                             FS_MAX_INODES * FS_MAX_DIRENTS);
}

static unsigned char *block_area(void *image)
{
    return block_bitmap(image) + FS_MAX_BLOCKS;
}

static struct fs_inode *ino_get(void *image, int ino)
{
    return &inode_table(image)[ino];
}

static struct fs_dirent *dir_slots(void *image, int dir_ino)
{
    return &dirent_table(image)[dir_ino * FS_MAX_DIRENTS];
}

/* ----------------------------------------------------------------------- */
/* Path parsing and lookup                                                 */
/* ----------------------------------------------------------------------- */

static int is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

/*
 * Validate an absolute path and split it into name components. Returns the
 * total component count including the root ("/" alone => 1), or a negative
 * -FS_* code. Components are 1..FS_MAX_NAME chars from [A-Za-z0-9_-]; no
 * empty components, no trailing slash (except "/"), total <= FS_MAX_PATH.
 */
static int parse_path(const char *path, char comp[][NAME_BUF])
{
    size_t len;
    size_t i = 0;
    int n = 0;

    if (path == NULL)
        return -FS_EINVAL;
    len = strlen(path);
    if (len == 0 || len > FS_MAX_PATH || path[0] != '/')
        return -FS_EINVAL;
    if (len == 1)
        return 1; /* root only */
    if (path[len - 1] == '/')
        return -FS_EINVAL; /* no trailing slash */

    while (path[i] == '/')
        i++;
    while (path[i] != '\0') {
        size_t start = i;
        size_t clen;
        size_t c;

        while (path[i] != '\0' && path[i] != '/') {
            if (!is_name_char(path[i]))
                return -FS_EINVAL;
            i++;
        }
        clen = i - start;
        if (clen == 0 || clen > (size_t)FS_MAX_NAME)
            return -FS_EINVAL;
        if (n >= MAX_COMP)
            return -FS_EINVAL;
        for (c = 0; c < clen; c++)
            comp[n][c] = path[start + c];
        comp[n][clen] = '\0';
        n++;

        if (path[i] == '/') {
            i++;
            if (path[i] == '\0' || path[i] == '/')
                return -FS_EINVAL; /* trailing or doubled slash */
        }
    }

    if (n + 1 > FS_MAX_DEPTH)
        return -FS_EINVAL;
    return n + 1;
}

static int dir_find(void *image, int dir_ino, const char *name)
{
    struct fs_dirent *slots = dir_slots(image, dir_ino);
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (slots[i].ino != NONE && strcmp(slots[i].name, name) == 0)
            return i;
    }
    return -1;
}

static int dir_free_slot(void *image, int dir_ino)
{
    struct fs_dirent *slots = dir_slots(image, dir_ino);
    int i;

    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (slots[i].ino == NONE)
            return i;
    }
    return -1;
}

/*
 * Resolve a path to its parent directory. On success *parent_ino is the
 * directory containing the final component and *slot is that component's
 * dirent index (-1 if the name does not exist). Missing intermediate
 * components => -FS_ENOENT; a file where a directory is needed =>
 * -FS_ENOTDIR.
 */
static int resolve(void *image, char comp[][NAME_BUF], int ncomp,
                   int *parent_ino, int *slot)
{
    int cur = ROOT_INO;
    int i;

    /* Walk the intermediate names only; the final name is looked up in the
     * resulting parent directory below. */
    for (i = 0; i < ncomp - 2; i++) {
        int s;

        if (ino_get(image, cur)->type != FS_DIR)
            return -FS_ENOTDIR;
        s = dir_find(image, cur, comp[i]);
        if (s < 0)
            return -FS_ENOENT;
        cur = dir_slots(image, cur)[s].ino;
    }

    if (ino_get(image, cur)->type != FS_DIR)
        return -FS_ENOTDIR;
    *parent_ino = cur;
    *slot = (ncomp == 1) ? -1 : dir_find(image, cur, comp[ncomp - 2]);
    return 0;
}

/* True if inode `anc` is encountered while walking the first n_leaf name
 * components from the root (used to reject moving a directory into itself). */
static int walk_hits(void *image, char comp[][NAME_BUF], int n_leaf, int anc)
{
    int cur = ROOT_INO;
    int i;

    for (i = 0; i < n_leaf; i++) {
        int s = dir_find(image, cur, comp[i]);

        if (s < 0)
            return 0;
        cur = dir_slots(image, cur)[s].ino;
        if (cur == anc)
            return 1;
    }
    return 0;
}

/* ----------------------------------------------------------------------- */
/* Allocation                                                              */
/* ----------------------------------------------------------------------- */

static int alloc_inode(void *image)
{
    struct fs_super *sb = sb_of(image);
    int i;

    if (sb->free_inodes <= 0)
        return -FS_ENOSPC;
    for (i = 0; i < FS_MAX_INODES; i++) {
        if (ino_get(image, i)->type == 0) {
            struct fs_inode *ip = ino_get(image, i);
            int b;

            ip->type = FS_FILE; /* caller overwrites for directories */
            ip->size = 0;
            ip->nlink = 0;
            ip->opens = 0;
            for (b = 0; b < FS_MAX_FILE_BLOCKS; b++)
                ip->blocks[b] = (int8_t)NONE;
            sb->free_inodes--;
            return i;
        }
    }
    return -FS_ENOSPC;
}

static void free_inode(void *image, int ino)
{
    struct fs_super *sb = sb_of(image);
    struct fs_inode *ip = ino_get(image, ino);

    ip->type = 0;
    ip->size = 0;
    ip->nlink = 0;
    ip->opens = 0;
    sb->free_inodes++;
}

static int alloc_block(void *image)
{
    struct fs_super *sb = sb_of(image);
    int i;

    if (sb->free_blocks <= 0)
        return -FS_ENOSPC;
    for (i = 0; i < FS_MAX_BLOCKS; i++) {
        if (!block_bitmap(image)[i]) {
            block_bitmap(image)[i] = 1;
            memset(block_area(image) + (size_t)i * FS_BLOCK_SIZE, 0,
                   FS_BLOCK_SIZE);
            sb->free_blocks--;
            return i;
        }
    }
    return -FS_ENOSPC;
}

static void release_block(void *image, int blk)
{
    struct fs_super *sb = sb_of(image);

    if (blk < 0 || blk >= FS_MAX_BLOCKS || !block_bitmap(image)[blk])
        return;
    block_bitmap(image)[blk] = 0;
    sb->free_blocks++;
}

static size_t blocks_for(size_t size)
{
    return size == 0 ? 0 : (size - 1) / FS_BLOCK_SIZE + 1;
}

/* Allocate the zero-filled data block for logical block index bi. */
static int ensure_block(void *image, int ino, size_t bi)
{
    struct fs_inode *ip = ino_get(image, ino);
    int blk;

    if (bi >= FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    if (ip->blocks[bi] != NONE)
        return 0;
    blk = alloc_block(image);
    if (blk < 0)
        return blk;
    ip->blocks[bi] = (int8_t)blk;
    return 0;
}

static void free_all_blocks(void *image, int ino)
{
    struct fs_inode *ip = ino_get(image, ino);
    int i;

    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++) {
        if (ip->blocks[i] != NONE) {
            release_block(image, ip->blocks[i]);
            ip->blocks[i] = (int8_t)NONE;
        }
    }
    ip->size = 0;
}

/* Remove a name. An inode whose last name goes away while no handle is open
 * is reclaimed at once; otherwise it survives until the last close. */
static void remove_name(void *image, int dir_ino, int slot)
{
    struct fs_dirent *de = &dir_slots(image, dir_ino)[slot];
    int ino = de->ino;
    struct fs_inode *ip = ino_get(image, ino);

    de->ino = NONE;
    de->name[0] = '\0';
    ip->nlink--;
    if (ip->nlink == 0 && ip->opens == 0) {
        if (ip->type == FS_FILE)
            free_all_blocks(image, ino);
        free_inode(image, ino);
    }
}

/* ----------------------------------------------------------------------- */
/* Validation helpers                                                      */
/* ----------------------------------------------------------------------- */

static int check_image(void *image)
{
    if (image == NULL)
        return -FS_EINVAL;
    if (sb_of(image)->magic != FS_MAGIC)
        return -FS_EINVAL;
    return 0;
}

static int check_mounted(void *image)
{
    int rc = check_image(image);

    if (rc < 0)
        return rc;
    if (!sb_of(image)->mounted)
        return -FS_EINVAL;
    return 0;
}

static int handle_ino(void *image, int fd)
{
    struct fs_super *sb = sb_of(image);

    if (fd < 0 || fd >= FS_MAX_OPEN || sb->handles[fd] == NONE)
        return -FS_EBADF;
    return sb->handles[fd];
}

/* ----------------------------------------------------------------------- */
/* Public API                                                              */
/* ----------------------------------------------------------------------- */

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    struct fs_super *sb;
    struct fs_inode *root;
    int i;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;

    memset(image, 0, FS_IMAGE_SIZE);
    sb = sb_of(image);
    sb->magic = FS_MAGIC;
    sb->mounted = 0;
    sb->free_blocks = FS_MAX_BLOCKS;
    sb->free_inodes = FS_MAX_INODES - 1; /* root occupies slot 0 */
    for (i = 0; i < FS_MAX_OPEN; i++)
        sb->handles[i] = NONE;

    root = ino_get(image, ROOT_INO);
    root->type = (int8_t)FS_DIR;
    root->size = 0;
    root->nlink = 1;
    root->opens = 0;
    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++)
        root->blocks[i] = (int8_t)NONE;

    for (i = 0; i < FS_MAX_INODES * FS_MAX_DIRENTS; i++) {
        dirent_table(image)[i].ino = NONE;
        dirent_table(image)[i].name[0] = '\0';
    }
    return 0;
}

int fs_mount(void *image, size_t len)
{
    struct fs_super *sb;
    int i;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    sb = sb_of(image);
    if (sb->magic != FS_MAGIC)
        return -FS_EINVAL;
    if (sb->mounted)
        return -FS_EBUSY;
    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (sb->handles[i] != NONE)
            return -FS_EBUSY;
    }
    sb->mounted = 1;
    for (i = 0; i < FS_MAX_OPEN; i++)
        sb->handles[i] = NONE;
    return 0;
}

int fs_unmount(void *image)
{
    struct fs_super *sb;
    int rc = check_mounted(image);
    int i;

    if (rc < 0)
        return rc;
    sb = sb_of(image);
    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (sb->handles[i] != NONE)
            return -FS_EBUSY;
    }
    sb->mounted = 0;
    return 0;
}

/* Create a file (want_dir == 0) or directory (want_dir != 0). */
static int make_entry(void *image, const char *path, int want_dir)
{
    char comp[MAX_COMP][NAME_BUF];
    int ncomp, rc, parent, slot, dslot, new_ino;
    struct fs_inode *ip;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    ncomp = parse_path(path, comp);
    if (ncomp < 0)
        return ncomp;
    if (ncomp == 1)
        return -FS_EEXIST; /* root already exists */

    rc = resolve(image, comp, ncomp, &parent, &slot);
    if (rc < 0)
        return rc;
    if (slot >= 0)
        return -FS_EEXIST;

    dslot = dir_free_slot(image, parent);
    if (dslot < 0)
        return -FS_ENOSPC; /* validate before allocating */
    new_ino = alloc_inode(image);
    if (new_ino < 0)
        return new_ino;

    ip = ino_get(image, new_ino);
    ip->type = (int8_t)(want_dir ? FS_DIR : FS_FILE);
    ip->nlink = 1;
    ip->size = 0;

    /* Publish only after every allocation succeeded. */
    dir_slots(image, parent)[dslot].ino = new_ino;
    strcpy(dir_slots(image, parent)[dslot].name, comp[ncomp - 2]);
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return make_entry(image, path, 1);
}

int fs_create(void *image, const char *path)
{
    return make_entry(image, path, 0);
}

int fs_unlink(void *image, const char *path)
{
    char comp[MAX_COMP][NAME_BUF];
    int ncomp, rc, parent, slot, ino;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    ncomp = parse_path(path, comp);
    if (ncomp < 0)
        return ncomp;
    if (ncomp == 1)
        return -FS_EINVAL; /* root cannot be removed */

    rc = resolve(image, comp, ncomp, &parent, &slot);
    if (rc < 0)
        return rc;
    if (slot < 0)
        return -FS_ENOENT;
    ino = dir_slots(image, parent)[slot].ino;
    if (ino_get(image, ino)->type == FS_DIR)
        return -FS_EISDIR;
    remove_name(image, parent, slot);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    char comp[MAX_COMP][NAME_BUF];
    int ncomp, rc, parent, slot, ino, i;
    struct fs_dirent *slots;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    ncomp = parse_path(path, comp);
    if (ncomp < 0)
        return ncomp;
    if (ncomp == 1)
        return -FS_EINVAL;

    rc = resolve(image, comp, ncomp, &parent, &slot);
    if (rc < 0)
        return rc;
    if (slot < 0)
        return -FS_ENOENT;
    ino = dir_slots(image, parent)[slot].ino;
    if (ino_get(image, ino)->type != FS_DIR)
        return -FS_ENOTDIR;

    slots = dir_slots(image, ino);
    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        if (slots[i].ino != NONE)
            return -FS_ENOTEMPTY;
    }
    remove_name(image, parent, slot);
    return 0;
}

int fs_open(void *image, const char *path)
{
    char comp[MAX_COMP][NAME_BUF];
    struct fs_super *sb;
    int ncomp, rc, parent, slot, ino, fd;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    sb = sb_of(image);
    ncomp = parse_path(path, comp);
    if (ncomp < 0)
        return ncomp;
    if (ncomp == 1)
        return -FS_EISDIR;

    rc = resolve(image, comp, ncomp, &parent, &slot);
    if (rc < 0)
        return rc;
    if (slot < 0)
        return -FS_ENOENT;
    ino = dir_slots(image, parent)[slot].ino;
    if (ino_get(image, ino)->type != FS_FILE)
        return -FS_EISDIR;

    for (fd = 0; fd < FS_MAX_OPEN; fd++) {
        if (sb->handles[fd] == NONE) {
            sb->handles[fd] = ino;
            ino_get(image, ino)->opens++;
            return fd;
        }
    }
    return -FS_EMFILE;
}

int fs_close(void *image, int fd)
{
    struct fs_super *sb;
    int rc, ino;
    struct fs_inode *ip;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    sb = sb_of(image);
    ino = handle_ino(image, fd);
    if (ino < 0)
        return -FS_EBADF;
    ip = ino_get(image, ino);

    ip->opens--;
    sb->handles[fd] = NONE;

    /* Last close of an already-unlinked file reclaims its storage now. */
    if (ip->nlink == 0 && ip->opens == 0) {
        free_all_blocks(image, ino);
        free_inode(image, ino);
    }
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    int rc, ino;
    struct fs_inode *ip;
    unsigned char *dst;
    size_t done = 0;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    if (buf == NULL && len != 0)
        return -FS_EINVAL;
    ino = handle_ino(image, fd);
    if (ino < 0)
        return -FS_EBADF;
    ip = ino_get(image, ino);
    if (ip->type != FS_FILE)
        return -FS_EISDIR;
    if (len == 0)
        return 0;
    if (off >= ip->size)
        return 0; /* at or past end: nothing transferred */
    if (len > ip->size - off)
        len = ip->size - off; /* short read across the end */

    dst = (unsigned char *)buf;
    while (done < len) {
        size_t pos = off + done;
        size_t bi = pos / FS_BLOCK_SIZE;
        size_t inside = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - inside;
        int blk = ip->blocks[bi];

        if (chunk > len - done)
            chunk = len - done;
        if (blk == NONE) {
            memset(dst + done, 0, chunk); /* hole reads as zero */
        } else {
            memcpy(dst + done,
                   block_area(image) + (size_t)blk * FS_BLOCK_SIZE + inside,
                   chunk);
        }
        done += chunk;
    }
    return (long)done;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    int rc, ino;
    struct fs_super *sb;
    struct fs_inode *ip;
    const unsigned char *src;
    size_t done = 0;
    size_t new_size, old_nb, new_nb, i;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    if (buf == NULL && len != 0)
        return -FS_EINVAL;
    ino = handle_ino(image, fd);
    if (ino < 0)
        return -FS_EBADF;
    ip = ino_get(image, ino);
    if (ip->type != FS_FILE)
        return -FS_EISDIR;
    if (len == 0)
        return 0;

    /* Validate the full operation before touching any state. */
    if (off > (size_t)FS_MAX_FILE_BYTES ||
        len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;
    new_size = off + len;
    if (new_size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    sb = sb_of(image);
    old_nb = blocks_for(ip->size);
    new_nb = blocks_for(new_size);
    {
        /* An overwrite inside an existing file may cover fewer blocks; only
         * a genuine growth needs free blocks. */
        size_t need = new_nb > old_nb ? new_nb - old_nb : 0;
        if (need > (size_t)sb->free_blocks)
            return -FS_ENOSPC;
    }

    /* Extend: every newly covered block is allocated zero-filled, so the
     * gap between the old end and off reads back as zero. */
    for (i = old_nb; i < new_nb; i++) {
        rc = ensure_block(image, ino, i);
        if (rc < 0)
            return rc;
    }
    if (new_size > ip->size)
        ip->size = new_size;

    src = (const unsigned char *)buf;
    while (done < len) {
        size_t pos = off + done;
        size_t bi = pos / FS_BLOCK_SIZE;
        size_t inside = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - inside;

        if (chunk > len - done)
            chunk = len - done;
        rc = ensure_block(image, ino, bi);
        if (rc < 0)
            return rc;
        memcpy(block_area(image) +
                   (size_t)ip->blocks[bi] * FS_BLOCK_SIZE + inside,
               src + done, chunk);
        done += chunk;
    }
    return (long)done;
}

int fs_truncate(void *image, int fd, size_t size)
{
    int rc, ino;
    struct fs_inode *ip;
    size_t old_nb, new_nb, i;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;
    ino = handle_ino(image, fd);
    if (ino < 0)
        return -FS_EBADF;
    ip = ino_get(image, ino);
    if (ip->type != FS_FILE)
        return -FS_EISDIR;

    old_nb = blocks_for(ip->size);
    new_nb = blocks_for(size);

    /* All validation happens before any block is touched. */
    if (new_nb > old_nb &&
        new_nb - old_nb > (size_t)sb_of(image)->free_blocks)
        return -FS_ENOSPC;

    if (new_nb > old_nb) {
        for (i = old_nb; i < new_nb; i++) {
            rc = ensure_block(image, ino, i); /* zero-filled extension */
            if (rc < 0)
                return rc;
        }
    } else if (new_nb < old_nb) {
        for (i = new_nb; i < old_nb; i++) {
            if (ip->blocks[i] != NONE) {
                release_block(image, ip->blocks[i]);
                ip->blocks[i] = (int8_t)NONE;
            }
        }
    }

    if (size < ip->size && new_nb > 0 && size % FS_BLOCK_SIZE != 0) {
        size_t bi = new_nb - 1;
        if (ip->blocks[bi] != NONE) {
            memset(block_area(image) +
                       (size_t)ip->blocks[bi] * FS_BLOCK_SIZE +
                       size % FS_BLOCK_SIZE,
                   0, FS_BLOCK_SIZE - (size % FS_BLOCK_SIZE));
        }
    }
    ip->size = size;
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    char ocomp[MAX_COMP][NAME_BUF];
    char ncomp[MAX_COMP][NAME_BUF];
    int oncomp, nncomp, rc, oparent, oslot, nparent, nslot, dslot;
    int src_ino, dst_ino, i;
    struct fs_inode *src_ip;
    struct fs_dirent *slots;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;

    oncomp = parse_path(oldpath, ocomp);
    if (oncomp < 0)
        return oncomp;
    nncomp = parse_path(newpath, ncomp);
    if (nncomp < 0)
        return nncomp;
    if (oncomp == 1 || nncomp == 1)
        return -FS_EINVAL; /* root cannot be renamed or replaced */

    rc = resolve(image, ocomp, oncomp, &oparent, &oslot);
    if (rc < 0)
        return rc;
    if (oslot < 0)
        return -FS_ENOENT;
    src_ino = dir_slots(image, oparent)[oslot].ino;
    src_ip = ino_get(image, src_ino);

    rc = resolve(image, ncomp, nncomp, &nparent, &nslot);
    if (rc < 0)
        return rc;

    /* A directory cannot be moved into its own subtree (or into itself). */
    if (src_ip->type == FS_DIR &&
        walk_hits(image, ncomp, nncomp - 2, src_ino))
        return -FS_EINVAL;

    if (nslot >= 0) {
        dst_ino = dir_slots(image, nparent)[nslot].ino;
        if (dst_ino == src_ino)
            return 0; /* rename onto itself: nothing to do */
        if (ino_get(image, dst_ino)->type != src_ip->type)
            return -FS_EINVAL; /* cannot replace a file with a dir or vice
                                  versa */
        if (src_ip->type == FS_DIR) {
            slots = dir_slots(image, dst_ino);
            for (i = 0; i < FS_MAX_DIRENTS; i++) {
                if (slots[i].ino != NONE)
                    return -FS_ENOTEMPTY;
            }
        }
    } else {
        /* Destination absent: make sure a slot exists before mutating. */
        if (dir_free_slot(image, nparent) < 0)
            return -FS_ENOSPC;
    }

    /* All checks passed; the remaining operations cannot fail. */
    if (nslot >= 0)
        remove_name(image, nparent, nslot); /* an open dst survives until
                                               its last close */
    dslot = dir_free_slot(image, nparent);

    dir_slots(image, oparent)[oslot].ino = NONE;
    dir_slots(image, oparent)[oslot].name[0] = '\0';
    dir_slots(image, nparent)[dslot].ino = src_ino;
    strcpy(dir_slots(image, nparent)[dslot].name, ncomp[nncomp - 2]);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    char comp[MAX_COMP][NAME_BUF];
    int ncomp, rc, parent, slot, ino;
    struct fs_inode *ip;

    rc = check_mounted(image);
    if (rc < 0)
        return rc;
    if (st == NULL)
        return -FS_EINVAL;
    ncomp = parse_path(path, comp);
    if (ncomp < 0)
        return ncomp;

    if (ncomp == 1) {
        st->type = FS_DIR;
        st->size = 0;
        return 0;
    }

    rc = resolve(image, comp, ncomp, &parent, &slot);
    if (rc < 0)
        return rc;
    if (slot < 0)
        return -FS_ENOENT;
    ino = dir_slots(image, parent)[slot].ino;
    ip = ino_get(image, ino);
    st->type = ip->type;
    st->size = (ip->type == FS_DIR) ? 0 : ip->size;
    return 0;
}

int fs_free_blocks(void *image)
{
    int rc = check_image(image); /* works while mounted or unmounted */

    if (rc < 0)
        return rc;
    return sb_of(image)->free_blocks;
}
