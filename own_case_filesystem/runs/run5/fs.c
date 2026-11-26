#include "fs.h"

#include <stdint.h>
#include <string.h>

/*
 * Image layout (FS_IMAGE_SIZE = 8192 bytes):
 *
 *   [0, 16)          superblock: magic (u32), rest reserved
 *   [16, 656)        inode table: FS_MAX_INODES records of 40 bytes
 *                      +0  type (u32, 0 = free, FS_FILE, FS_DIR)
 *                      +4  size (u32)
 *                      +8  block map: FS_MAX_FILE_BLOCKS bytes
 *   [656, 2576)      directory-entry table: one 6-entry table per inode,
 *                      entry = 16-byte name + inode byte + 3 pad = 20 bytes
 *   [4096, 8192)     data blocks: FS_MAX_BLOCKS blocks of FS_BLOCK_SIZE
 *
 * Inode 0 is the root directory.  A file of size s owns ceil(s/64) blocks,
 * recorded in its block map; every byte of every owned block is kept zero
 * unless written, so never-written bytes read as zero.
 */

#define FS_MAGIC 0x46465346u /* "FSFS" */

#define INODE_OFF 16u
#define INODE_REC 40u
#define INODE_SIZE_OFF 4u
#define INODE_BLOCKS_OFF 8u

#define DIRENT_OFF (INODE_OFF + FS_MAX_INODES * INODE_REC)
#define DIRENT_REC 20u
#define DIRENT_INO_OFF 16u

#define DATA_OFF 4096u

#define MAX_COMPS (FS_MAX_DEPTH - 1)
#define BLOCK_NONE 0xFFu

typedef struct {
    int used;
    unsigned gen;
    int ino;
    void *image;
} open_handle;

static open_handle handles[FS_MAX_OPEN];
static void *mounted_image;

/* ------------------------------------------------------------------ */
/* Raw image access (alignment-safe)                                   */
/* ------------------------------------------------------------------ */

static uint32_t load_u32(const void *image, size_t off)
{
    uint32_t value = 0;
    memcpy(&value, (const unsigned char *)image + off, sizeof value);
    return value;
}

static void store_u32(void *image, size_t off, uint32_t value)
{
    memcpy((unsigned char *)image + off, &value, sizeof value);
}

static int image_ok(const void *image)
{
    return image != NULL && load_u32(image, 0) == FS_MAGIC;
}

/* ------------------------------------------------------------------ */
/* Inodes                                                              */
/* ------------------------------------------------------------------ */

static size_t inode_off(int ino)
{
    return INODE_OFF + (size_t)ino * INODE_REC;
}

static int inode_type(const void *image, int ino)
{
    return (int)load_u32(image, inode_off(ino));
}

static void inode_set_type(void *image, int ino, int type)
{
    store_u32(image, inode_off(ino), (uint32_t)type);
}

static uint32_t inode_size(const void *image, int ino)
{
    return load_u32(image, inode_off(ino) + INODE_SIZE_OFF);
}

static void inode_set_size(void *image, int ino, uint32_t size)
{
    store_u32(image, inode_off(ino) + INODE_SIZE_OFF, size);
}

static unsigned inode_block(const void *image, int ino, unsigned idx)
{
    return ((const unsigned char *)image)[inode_off(ino) + INODE_BLOCKS_OFF + idx];
}

static void inode_set_block(void *image, int ino, unsigned idx, unsigned blk)
{
    ((unsigned char *)image)[inode_off(ino) + INODE_BLOCKS_OFF + idx] =
        (unsigned char)blk;
}

static void inode_clear(void *image, int ino)
{
    memset((unsigned char *)image + inode_off(ino), 0, INODE_REC);
}

static int alloc_inode(const void *image)
{
    int i;
    for (i = 0; i < FS_MAX_INODES; i++)
        if (inode_type(image, i) == 0)
            return i;
    return -1;
}

static unsigned blocks_for_size(uint32_t size)
{
    return (unsigned)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

static uint64_t used_block_mask(const void *image)
{
    uint64_t mask = 0;
    int ino;
    for (ino = 0; ino < FS_MAX_INODES; ino++) {
        unsigned nb, j;
        if (inode_type(image, ino) != FS_FILE)
            continue;
        nb = blocks_for_size(inode_size(image, ino));
        if (nb > FS_MAX_FILE_BLOCKS)
            nb = FS_MAX_FILE_BLOCKS;
        for (j = 0; j < nb; j++) {
            unsigned b = inode_block(image, ino, j);
            if (b < FS_MAX_BLOCKS)
                mask |= 1ull << b;
        }
    }
    return mask;
}

/* ------------------------------------------------------------------ */
/* Directory entries                                                   */
/* ------------------------------------------------------------------ */

static size_t dirent_base(int dirino)
{
    return DIRENT_OFF + (size_t)dirino * (FS_MAX_DIRENTS * DIRENT_REC);
}

static int dir_find_slot(const void *image, int dirino, const char *name,
                         int *ino_out, int *slot_out)
{
    const unsigned char *base =
        (const unsigned char *)image + dirent_base(dirino);
    size_t nlen = strlen(name);
    int i;

    if (nlen > FS_MAX_NAME)
        return 0;
    for (i = 0; i < FS_MAX_DIRENTS; i++) {
        const unsigned char *e = base + (size_t)i * DIRENT_REC;
        if (e[0] == '\0')
            continue;
        if (memcmp(e, name, nlen) == 0 && e[nlen] == '\0') {
            if (ino_out != NULL)
                *ino_out = (int)e[DIRENT_INO_OFF];
            if (slot_out != NULL)
                *slot_out = i;
            return 1;
        }
    }
    return 0;
}

static int dir_free_slot(const void *image, int dirino)
{
    const unsigned char *base =
        (const unsigned char *)image + dirent_base(dirino);
    int i;
    for (i = 0; i < FS_MAX_DIRENTS; i++)
        if (base[(size_t)i * DIRENT_REC] == '\0')
            return i;
    return -1;
}

static void dir_set(void *image, int dirino, int slot, const char *name, int ino)
{
    unsigned char *e =
        (unsigned char *)image + dirent_base(dirino) + (size_t)slot * DIRENT_REC;
    size_t nlen = strlen(name);

    if (nlen > FS_MAX_NAME)
        nlen = FS_MAX_NAME;
    memset(e, 0, DIRENT_REC);
    memcpy(e, name, nlen);
    e[nlen] = '\0';
    e[DIRENT_INO_OFF] = (unsigned char)ino;
}

static void dir_clear_slot(void *image, int dirino, int slot)
{
    memset((unsigned char *)image + dirent_base(dirino) +
               (size_t)slot * DIRENT_REC,
           0, DIRENT_REC);
}

static int dir_is_empty(const void *image, int dirino)
{
    const unsigned char *base =
        (const unsigned char *)image + dirent_base(dirino);
    int i;
    for (i = 0; i < FS_MAX_DIRENTS; i++)
        if (base[(size_t)i * DIRENT_REC] != '\0')
            return 0;
    return 1;
}

static int inode_is_linked(const void *image, int ino)
{
    int d, i;
    for (d = 0; d < FS_MAX_INODES; d++) {
        const unsigned char *base;
        if (inode_type(image, d) != FS_DIR)
            continue;
        base = (const unsigned char *)image + dirent_base(d);
        for (i = 0; i < FS_MAX_DIRENTS; i++) {
            const unsigned char *e = base + (size_t)i * DIRENT_REC;
            if (e[0] != '\0' && (int)e[DIRENT_INO_OFF] == ino)
                return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

static int any_handle_open(void)
{
    int i;
    for (i = 0; i < FS_MAX_OPEN; i++)
        if (handles[i].used)
            return 1;
    return 0;
}

static int handle_on_inode(void *image, int ino)
{
    int i;
    for (i = 0; i < FS_MAX_OPEN; i++)
        if (handles[i].used && handles[i].image == image &&
            handles[i].ino == ino)
            return 1;
    return 0;
}

static int handle_lookup(void *image, int fd, int *ino_out)
{
    int slot;
    unsigned gen;

    if (fd < 0)
        return -1;
    slot = fd % FS_MAX_OPEN;
    gen = (unsigned)(fd / FS_MAX_OPEN);
    if (!handles[slot].used)
        return -1;
    if (handles[slot].gen != gen)
        return -1;
    if (handles[slot].image != image)
        return -1;
    *ino_out = handles[slot].ino;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Path parsing and resolution                                         */
/* ------------------------------------------------------------------ */

static int name_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static int parse_path(const char *path, char comps[][FS_MAX_NAME + 1],
                      int *ncomp)
{
    size_t len, pos;
    int n;

    if (path == NULL || path[0] != '/')
        return -FS_EINVAL;
    len = strlen(path);
    if (len > FS_MAX_PATH)
        return -FS_EINVAL;
    if (len == 1) {
        *ncomp = 0;
        return 0;
    }
    if (path[len - 1] == '/')
        return -FS_EINVAL;

    n = 0;
    pos = 1;
    while (pos < len) {
        size_t start = pos, clen;
        while (pos < len && path[pos] != '/') {
            if (!name_char((unsigned char)path[pos]))
                return -FS_EINVAL;
            pos++;
        }
        clen = pos - start;
        if (clen == 0 || clen > FS_MAX_NAME)
            return -FS_EINVAL;
        if (n >= MAX_COMPS)
            return -FS_EINVAL;
        memcpy(comps[n], path + start, clen);
        comps[n][clen] = '\0';
        n++;
        if (pos < len)
            pos++; /* skip the separating slash */
    }
    *ncomp = n;
    return 0;
}

static int resolve_path(const void *image, char comps[][FS_MAX_NAME + 1],
                        int ncomp, int *ino_out, int *parent_out,
                        int *slot_out)
{
    int cur, i;

    if (ncomp == 0) {
        *ino_out = 0;
        if (parent_out != NULL)
            *parent_out = -1;
        if (slot_out != NULL)
            *slot_out = -1;
        return 0;
    }

    cur = 0;
    for (i = 0; i < ncomp; i++) {
        int next = -1, slot = -1;
        if (inode_type(image, cur) != FS_DIR)
            return -FS_ENOTDIR;
        if (!dir_find_slot(image, cur, comps[i], &next, &slot))
            return -FS_ENOENT;
        if (i == ncomp - 1) {
            if (parent_out != NULL)
                *parent_out = cur;
            if (slot_out != NULL)
                *slot_out = slot;
        }
        cur = next;
    }
    *ino_out = cur;
    return 0;
}

static int resolve_for_path(void *image, const char *path, int *ino_out,
                            int *parent_out, int *slot_out)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int ncomp, rc;

    rc = parse_path(path, comps, &ncomp);
    if (rc < 0)
        return rc;
    if (!image_ok(image))
        return -FS_EINVAL;
    return resolve_path(image, comps, ncomp, ino_out, parent_out, slot_out);
}

static int create_entry(void *image, const char *path, int type)
{
    char comps[MAX_COMPS][FS_MAX_NAME + 1];
    int ncomp, rc, cur, i, slot, ino;
    int next = -1, existing = -1;

    rc = parse_path(path, comps, &ncomp);
    if (rc < 0)
        return rc;
    if (!image_ok(image))
        return -FS_EINVAL;
    if (ncomp == 0)
        return -FS_EEXIST; /* the root already exists */

    cur = 0;
    for (i = 0; i < ncomp - 1; i++) {
        if (inode_type(image, cur) != FS_DIR)
            return -FS_ENOTDIR;
        if (!dir_find_slot(image, cur, comps[i], &next, NULL))
            return -FS_ENOENT;
        cur = next;
    }
    if (inode_type(image, cur) != FS_DIR)
        return -FS_ENOTDIR;
    if (dir_find_slot(image, cur, comps[ncomp - 1], &existing, NULL))
        return -FS_EEXIST;

    slot = dir_free_slot(image, cur);
    if (slot < 0)
        return -FS_ENOSPC;
    ino = alloc_inode(image);
    if (ino < 0)
        return -FS_ENOSPC;

    inode_clear(image, ino);
    inode_set_type(image, ino, type);
    inode_set_size(image, ino, 0);
    dir_set(image, cur, slot, comps[ncomp - 1], ino);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Block and byte transport                                            */
/* ------------------------------------------------------------------ */

static int ensure_blocks(void *image, int ino, unsigned old_nb,
                         unsigned new_nb)
{
    uint64_t used;
    unsigned need, b, free_count, pos;

    if (new_nb > FS_MAX_FILE_BLOCKS)
        return -FS_EFBIG;
    if (new_nb <= old_nb)
        return 0;
    need = new_nb - old_nb;
    used = used_block_mask(image);
    free_count = 0;
    for (b = 0; b < (unsigned)FS_MAX_BLOCKS; b++)
        if (!(used & (1ull << b)))
            free_count++;
    if (need > free_count)
        return -FS_ENOSPC;

    pos = 0;
    for (b = 0; b < (unsigned)FS_MAX_BLOCKS && pos < need; b++) {
        if (used & (1ull << b))
            continue;
        memset((unsigned char *)image + DATA_OFF + (size_t)b * FS_BLOCK_SIZE,
               0, FS_BLOCK_SIZE);
        inode_set_block(image, ino, old_nb + pos, b);
        pos++;
    }
    return 0;
}

static void zero_region(void *image, int ino, uint32_t from, uint32_t to)
{
    while (from < to) {
        unsigned idx = from / FS_BLOCK_SIZE;
        unsigned off = from % FS_BLOCK_SIZE;
        uint32_t n = (uint32_t)FS_BLOCK_SIZE - off;
        unsigned bno;

        if (n > to - from)
            n = to - from;
        bno = inode_block(image, ino, idx);
        memset((unsigned char *)image + DATA_OFF +
                   (size_t)bno * FS_BLOCK_SIZE + off,
               0, n);
        from += n;
    }
}

static void copy_in(void *image, int ino, uint32_t off, const void *src,
                    size_t len)
{
    const unsigned char *s = (const unsigned char *)src;
    while (len > 0) {
        unsigned idx = off / FS_BLOCK_SIZE;
        unsigned within = off % FS_BLOCK_SIZE;
        size_t n = (size_t)FS_BLOCK_SIZE - within;
        unsigned bno;

        if (n > len)
            n = len;
        bno = inode_block(image, ino, idx);
        memcpy((unsigned char *)image + DATA_OFF +
                   (size_t)bno * FS_BLOCK_SIZE + within,
               s, n);
        off += (uint32_t)n;
        s += n;
        len -= n;
    }
}

static void copy_out(const void *image, int ino, uint32_t off, void *dst,
                     size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    while (len > 0) {
        unsigned idx = off / FS_BLOCK_SIZE;
        unsigned within = off % FS_BLOCK_SIZE;
        size_t n = (size_t)FS_BLOCK_SIZE - within;
        unsigned bno;

        if (n > len)
            n = len;
        bno = inode_block(image, ino, idx);
        memcpy(d, (const unsigned char *)image + DATA_OFF +
                      (size_t)bno * FS_BLOCK_SIZE + within,
               n);
        off += (uint32_t)n;
        d += n;
        len -= n;
    }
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
    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;

    memset(image, 0, FS_IMAGE_SIZE);
    store_u32(image, 0, FS_MAGIC);
    inode_set_type(image, 0, FS_DIR);
    inode_set_size(image, 0, 0);
    if (mounted_image == image)
        mounted_image = NULL;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (image == NULL || len != (size_t)FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (!image_ok(image))
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    mounted_image = image;
    return 0;
}

int fs_unmount(void *image)
{
    if (image == NULL || !image_ok(image))
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    if (mounted_image == image)
        mounted_image = NULL;
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return create_entry(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return create_entry(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    int ino = -1, parent = -1, slot = -1, rc;

    rc = resolve_for_path(image, path, &ino, &parent, &slot);
    if (rc < 0)
        return rc;
    if (inode_type(image, ino) != FS_FILE)
        return -FS_EISDIR;

    dir_clear_slot(image, parent, slot);
    if (!inode_is_linked(image, ino) && !handle_on_inode(image, ino))
        inode_clear(image, ino);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    int ino = -1, parent = -1, slot = -1, rc;

    rc = resolve_for_path(image, path, &ino, &parent, &slot);
    if (rc < 0)
        return rc;
    if (inode_type(image, ino) != FS_DIR)
        return -FS_ENOTDIR;
    if (ino == 0)
        return -FS_EBUSY;
    if (!dir_is_empty(image, ino))
        return -FS_ENOTEMPTY;

    dir_clear_slot(image, parent, slot);
    inode_clear(image, ino);
    return 0;
}

int fs_open(void *image, const char *path)
{
    int ino = -1, rc, slot, i;

    rc = resolve_for_path(image, path, &ino, NULL, NULL);
    if (rc < 0)
        return rc;
    if (inode_type(image, ino) != FS_FILE)
        return -FS_EISDIR;

    slot = -1;
    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (!handles[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -FS_EMFILE;

    handles[slot].used = 1;
    handles[slot].ino = ino;
    handles[slot].image = image;
    return (int)(handles[slot].gen * (unsigned)FS_MAX_OPEN + (unsigned)slot);
}

int fs_close(void *image, int fd)
{
    int slot, ino;
    unsigned gen;

    if (fd < 0)
        return -FS_EBADF;
    slot = fd % FS_MAX_OPEN;
    gen = (unsigned)(fd / FS_MAX_OPEN);
    if (!handles[slot].used || handles[slot].gen != gen ||
        handles[slot].image != image)
        return -FS_EBADF;

    ino = handles[slot].ino;
    handles[slot].used = 0;
    handles[slot].ino = -1;
    handles[slot].image = NULL;
    handles[slot].gen = gen + 1;

    if (inode_type(image, ino) == FS_FILE && !inode_is_linked(image, ino) &&
        !handle_on_inode(image, ino))
        inode_clear(image, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    int ino;
    uint32_t size;
    size_t n;

    if (handle_lookup(image, fd, &ino) < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;

    size = inode_size(image, ino);
    if (off >= (size_t)size)
        return 0;
    n = (size_t)size - off;
    if (n > len)
        n = len;
    copy_out(image, ino, (uint32_t)off, buf, n);
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    int ino, rc;
    uint32_t old_size, new_size;
    unsigned old_nb, new_nb;

    if (handle_lookup(image, fd, &ino) < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (len > (size_t)FS_MAX_FILE_BYTES ||
        off > (size_t)FS_MAX_FILE_BYTES - len)
        return -FS_EFBIG;

    old_size = inode_size(image, ino);
    new_size = (uint32_t)(off + len);
    old_nb = blocks_for_size(old_size);
    new_nb = blocks_for_size(new_size);

    rc = ensure_blocks(image, ino, old_nb, new_nb);
    if (rc < 0)
        return rc;

    if (new_size > old_size && off > (size_t)old_size)
        zero_region(image, ino, old_size, (uint32_t)off);
    copy_in(image, ino, (uint32_t)off, buf, len);
    if (new_size > old_size)
        inode_set_size(image, ino, new_size);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    int ino, rc;
    uint32_t old_size, new_size;
    unsigned old_nb, new_nb, j;

    if (handle_lookup(image, fd, &ino) < 0)
        return -FS_EBADF;
    if (size > (size_t)FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    old_size = inode_size(image, ino);
    new_size = (uint32_t)size;
    if (new_size == old_size)
        return 0;

    old_nb = blocks_for_size(old_size);
    new_nb = blocks_for_size(new_size);

    if (new_size > old_size) {
        rc = ensure_blocks(image, ino, old_nb, new_nb);
        if (rc < 0)
            return rc;
        zero_region(image, ino, old_size, new_size);
    } else {
        for (j = new_nb; j < old_nb; j++)
            inode_set_block(image, ino, j, BLOCK_NONE);
        if (new_nb > 0) {
            uint32_t block_end = new_nb * (uint32_t)FS_BLOCK_SIZE;
            if (block_end > new_size)
                zero_region(image, ino, new_size, block_end);
        }
    }
    inode_set_size(image, ino, new_size);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    int ino = -1, rc, type;

    if (st == NULL)
        return -FS_EINVAL;
    rc = resolve_for_path(image, path, &ino, NULL, NULL);
    if (rc < 0)
        return rc;

    type = inode_type(image, ino);
    if (type != FS_FILE && type != FS_DIR)
        return -FS_ENOENT;
    st->type = type;
    st->size = (type == FS_FILE) ? (size_t)inode_size(image, ino) : 0;
    return 0;
}

int fs_free_blocks(void *image)
{
    uint64_t used;
    int b, free_count = 0;

    if (!image_ok(image))
        return -FS_EINVAL;
    used = used_block_mask(image);
    for (b = 0; b < FS_MAX_BLOCKS; b++)
        if (!(used & (1ull << b)))
            free_count++;
    return free_count;
}
