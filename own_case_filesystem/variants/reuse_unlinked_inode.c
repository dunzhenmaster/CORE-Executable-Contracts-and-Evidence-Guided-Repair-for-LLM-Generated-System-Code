#include "fs.h"

#include <stdint.h>
#include <string.h>

#define FS_MAGIC 0x46535953u /* "FSYS" */

typedef struct {
    uint16_t ino; /* 0xFFFF when the slot is unused */
    char name[FS_MAX_NAME + 1];
} fs_dirent_s;

typedef struct {
    uint8_t used;
    uint8_t type;
    uint8_t unlinked; /* name removed, inode waits for the last close */
    uint8_t opencnt;
    uint32_t size;
    uint16_t nblocks;
    uint16_t blocks[FS_MAX_FILE_BLOCKS];
    uint8_t nents;
    fs_dirent_s ents[FS_MAX_DIRENTS];
} fs_inode_s;

typedef struct {
    uint8_t used;
    int ino;
} fs_handle_s;

typedef struct {
    uint32_t magic;
    fs_inode_s inodes[FS_MAX_INODES];
    uint8_t block_used[FS_MAX_BLOCKS];
    uint8_t data[FS_MAX_BLOCKS][FS_BLOCK_SIZE];
    fs_handle_s handles[FS_MAX_OPEN];
} fs_image_s;

_Static_assert(sizeof(fs_image_s) <= FS_IMAGE_SIZE, "fs_image_s exceeds FS_IMAGE_SIZE");

static fs_image_s *img(void *image) { return (fs_image_s *)image; }

static int valid_image(void *image) {
    return image != NULL && img(image)->magic == FS_MAGIC;
}

static int count_free(const fs_image_s *f) {
    int n = 0;
    for (int i = 0; i < FS_MAX_BLOCKS; i++) n += f->block_used[i] == 0;
    return n;
}

static int blocks_for(size_t size) {
    return (int)((size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE);
}

static int find_child(const fs_image_s *f, int dir, const char *name) {
    const fs_inode_s *d = &f->inodes[dir];
    for (int i = 0; i < (int)d->nents; i++)
        if (strcmp(d->ents[i].name, name) == 0) return d->ents[i].ino;
    return -1;
}

static void free_inode(fs_image_s *f, int ino) {
    fs_inode_s *n = &f->inodes[ino];
    for (int i = 0; i < n->nblocks; i++) f->block_used[n->blocks[i]] = 0;
    memset(n, 0, sizeof *n);
}

static int alloc_inode(fs_image_s *f, int type) {
    for (int i = 0; i < FS_MAX_INODES; i++) {
        if (!f->inodes[i].used ||
            (f->inodes[i].unlinked && f->inodes[i].opencnt > 0)) {
            memset(&f->inodes[i], 0, sizeof f->inodes[i]);
            f->inodes[i].used = 1;
            f->inodes[i].type = (uint8_t)type;
            return i;
        }
    }
    return -FS_ENOSPC;
}

/* Grow the block list to `want` blocks. All-or-nothing: the free count is
 * checked before any block is marked, so a failure leaves the inode untouched. */
static int alloc_blocks(fs_image_s *f, fs_inode_s *n, int want) {
    int have = n->nblocks;
    if (want <= have) return 0;
    int need = want - have;
    if (count_free(f) < need) return -FS_ENOSPC;
    for (int i = 0; i < FS_MAX_BLOCKS && need > 0; i++) {
        if (!f->block_used[i]) {
            f->block_used[i] = 1;
            n->blocks[n->nblocks++] = (uint16_t)i;
            need--;
        }
    }
    return 0;
}

/* Parse an absolute path into components. Returns 0 or -FS_EINVAL. */
static int parse_path(const char *path, char comps[][FS_MAX_NAME + 1], int *ncomp) {
    size_t len = 0;
    if (path == NULL) return -FS_EINVAL;
    while (path[len] != '\0') {
        len++;
        if (len > (size_t)FS_MAX_PATH) return -FS_EINVAL;
    }
    if (len == 0 || path[0] != '/') return -FS_EINVAL;
    if (len == 1) {
        *ncomp = 0;
        return 0;
    }
    if (path[len - 1] == '/') return -FS_EINVAL;

    int n = 0;
    size_t i = 1;
    while (i < len) {
        size_t start = i;
        while (i < len && path[i] != '/') i++;
        size_t clen = i - start;
        if (clen == 0 || clen > (size_t)FS_MAX_NAME) return -FS_EINVAL;
        for (size_t k = 0; k < clen; k++) {
            char c = path[start + k];
            int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                     (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok) return -FS_EINVAL;
        }
        if (n >= FS_MAX_DEPTH - 1) return -FS_EINVAL;
        memcpy(comps[n], path + start, clen);
        comps[n][clen] = '\0';
        n++;
        if (i < len) i++; /* skip the '/' */
    }
    *ncomp = n;
    return 0;
}

/* Walk `comps[0..n)` from the root. Sets *out to the reached inode. */
static int walk(const fs_image_s *f, char comps[][FS_MAX_NAME + 1], int n, int *out) {
    int cur = 0;
    for (int i = 0; i < n; i++) {
        if (f->inodes[cur].type != FS_DIR) return -FS_ENOTDIR;
        int next = find_child(f, cur, comps[i]);
        if (next < 0) return -FS_ENOENT;
        cur = next;
    }
    *out = cur;
    return 0;
}

/* Resolve the parent of the final component. */
static int walk_parent(const fs_image_s *f, char comps[][FS_MAX_NAME + 1], int n,
                       int *parent) {
    int rc = walk(f, comps, n - 1, parent);
    if (rc != 0) return rc;
    if (f->inodes[*parent].type != FS_DIR) return -FS_ENOTDIR;
    return 0;
}

static void remove_child(fs_image_s *f, int dir, int ino, const char *name) {
    fs_inode_s *d = &f->inodes[dir];
    for (int i = 0; i < (int)d->nents; i++) {
        if (d->ents[i].ino == (uint16_t)ino && strcmp(d->ents[i].name, name) == 0) {
            for (int j = i; j + 1 < (int)d->nents; j++) d->ents[j] = d->ents[j + 1];
            d->nents--;
            return;
        }
    }
}

static fs_inode_s *fd_inode(fs_image_s *f, int fd) {
    if (fd < 0 || fd >= FS_MAX_OPEN) return NULL;
    if (!f->handles[fd].used) return NULL;
    return &f->inodes[f->handles[fd].ino];
}

static void zero_range(fs_image_s *f, fs_inode_s *n, size_t from, size_t to) {
    for (size_t pos = from; pos < to; pos++) {
        size_t blk = pos / FS_BLOCK_SIZE;
        size_t off = pos % FS_BLOCK_SIZE;
        f->data[n->blocks[blk]][off] = 0;
    }
}

size_t fs_image_size(void) { return FS_IMAGE_SIZE; }

int fs_format(void *image, size_t len) {
    if (image == NULL || len != FS_IMAGE_SIZE) return -FS_EINVAL;
    memset(image, 0, FS_IMAGE_SIZE);
    fs_image_s *f = img(image);
    f->magic = FS_MAGIC;
    f->inodes[0].used = 1;
    f->inodes[0].type = FS_DIR;
    return 0;
}

int fs_mount(void *image, size_t len) {
    if (image == NULL || len != FS_IMAGE_SIZE) return -FS_EINVAL;
    fs_image_s *f = img(image);
    if (f->magic != FS_MAGIC) return -FS_EINVAL;
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (f->handles[i].used) return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (f->handles[i].used) return -FS_EBUSY;
    return 0;
}

static int make_node(void *image, const char *path, int type) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int rc = parse_path(path, comps, &n);
    if (rc != 0) return rc;
    if (n == 0) return -FS_EEXIST; /* the root exists */

    int parent = 0;
    rc = walk_parent(f, comps, n, &parent);
    if (rc != 0) return rc;
    if (find_child(f, parent, comps[n - 1]) >= 0) return -FS_EEXIST;
    if (f->inodes[parent].nents >= FS_MAX_DIRENTS) return -FS_ENOSPC;

    int ino = alloc_inode(f, type);
    if (ino < 0) return ino;
    fs_inode_s *d = &f->inodes[parent];
    d->ents[d->nents].ino = (uint16_t)ino;
    memcpy(d->ents[d->nents].name, comps[n - 1], strlen(comps[n - 1]) + 1);
    d->nents++;
    return 0;
}

int fs_mkdir(void *image, const char *path) { return make_node(image, path, FS_DIR); }

int fs_create(void *image, const char *path) { return make_node(image, path, FS_FILE); }

static int remove_node(void *image, const char *path, int want_dir) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int rc = parse_path(path, comps, &n);
    if (rc != 0) return rc;
    if (n == 0) return want_dir ? -FS_EINVAL : -FS_EISDIR; /* root */

    int parent = 0;
    rc = walk_parent(f, comps, n, &parent);
    if (rc != 0) return rc;
    int ino = find_child(f, parent, comps[n - 1]);
    if (ino < 0) return -FS_ENOENT;
    fs_inode_s *node = &f->inodes[ino];

    if (want_dir) {
        if (node->type != FS_DIR) return -FS_ENOTDIR;
        if (node->nents != 0) return -FS_ENOTEMPTY;
    } else {
        if (node->type == FS_DIR) return -FS_EISDIR;
    }

    remove_child(f, parent, ino, comps[n - 1]);
    if (want_dir) {
        free_inode(f, ino);
    } else {
        node->unlinked = 1;
        if (node->opencnt == 0) free_inode(f, ino);
    }
    return 0;
}

int fs_unlink(void *image, const char *path) { return remove_node(image, path, 0); }

int fs_rmdir(void *image, const char *path) { return remove_node(image, path, 1); }

int fs_rename(void *image, const char *oldpath, const char *newpath) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    char oc[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    char nc[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int on = 0, nn = 0, op = 0, np = 0, oino, nino;
    int rc;

    rc = parse_path(oldpath, oc, &on);
    if (rc != 0) return rc;
    rc = parse_path(newpath, nc, &nn);
    if (rc != 0) return rc;
    if (on == 0 || nn == 0) return -FS_EINVAL; /* the root cannot be renamed */

    rc = walk_parent(f, oc, on, &op);
    if (rc != 0) return rc;
    oino = find_child(f, op, oc[on - 1]);
    if (oino < 0) return -FS_ENOENT;
    rc = walk_parent(f, nc, nn, &np);
    if (rc != 0) return rc;

    if (op == np && strcmp(oc[on - 1], nc[nn - 1]) == 0) return 0; /* same path */

    fs_inode_s *o = &f->inodes[oino];
    if (o->type == FS_DIR && nn > on) {
        int prefix = 1;
        for (int i = 0; i < on; i++)
            if (strcmp(oc[i], nc[i]) != 0) { prefix = 0; break; }
        if (prefix) return -FS_EINVAL; /* directory into its own subtree */
    }

    nino = find_child(f, np, nc[nn - 1]);
    if (nino >= 0) {
        fs_inode_s *t = &f->inodes[nino];
        if (o->type == FS_FILE && t->type == FS_DIR) return -FS_EISDIR;
        if (o->type == FS_DIR && t->type == FS_FILE) return -FS_ENOTDIR;
        if (t->type == FS_DIR && t->nents != 0) return -FS_ENOTEMPTY;
    } else if (np != op && f->inodes[np].nents >= FS_MAX_DIRENTS) {
        return -FS_ENOSPC;
    }

    /* All checks passed: commit. */
    remove_child(f, op, oino, oc[on - 1]);
    if (nino >= 0) {
        remove_child(f, np, nino, nc[nn - 1]);
        fs_inode_s *t = &f->inodes[nino];
        if (t->type == FS_FILE) {
            t->unlinked = 1;
            if (t->opencnt == 0) free_inode(f, nino);
        } else {
            free_inode(f, nino);
        }
    }
    {
        fs_inode_s *d = &f->inodes[np];
        d->ents[d->nents].ino = (uint16_t)oino;
        memcpy(d->ents[d->nents].name, nc[nn - 1], strlen(nc[nn - 1]) + 1);
        d->nents++;
    }
    return 0;
}

int fs_open(void *image, const char *path) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int rc = parse_path(path, comps, &n);
    if (rc != 0) return rc;
    int ino = 0;
    rc = walk(f, comps, n, &ino);
    if (rc != 0) return rc;
    if (f->inodes[ino].type != FS_FILE) return -FS_EISDIR;

    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (!f->handles[i].used) {
            f->handles[i].used = 1;
            f->handles[i].ino = ino;
            f->inodes[ino].opencnt++;
            return i;
        }
    }
    return -FS_EMFILE;
}

int fs_close(void *image, int fd) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    fs_inode_s *node = fd_inode(f, fd);
    if (node == NULL) return -FS_EBADF;
    int ino = f->handles[fd].ino;
    f->handles[fd].used = 0;
    node->opencnt--;
    if (node->unlinked && node->opencnt == 0) free_inode(f, ino);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    fs_inode_s *node = fd_inode(f, fd);
    if (node == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (off >= node->size) return 0;
    size_t n = node->size - off;
    if (n > len) n = len;
    for (size_t i = 0; i < n; i++) {
        size_t pos = off + i;
        size_t blk = pos / FS_BLOCK_SIZE;
        size_t boff = pos % FS_BLOCK_SIZE;
        ((unsigned char *)buf)[i] = f->data[node->blocks[blk]][boff];
    }
    return (long)n;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    fs_inode_s *node = fd_inode(f, fd);
    if (node == NULL) return -FS_EBADF;
    if (len == 0) return 0;
    if (buf == NULL) return -FS_EINVAL;
    if (off > FS_MAX_FILE_BYTES || len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    size_t end = off + len;
    size_t newsize = node->size > end ? node->size : end;
    int rc = alloc_blocks(f, node, blocks_for(newsize));
    if (rc != 0) return rc;

    if (off > node->size) zero_range(f, node, node->size, off);
    for (size_t i = 0; i < len; i++) {
        size_t pos = off + i;
        size_t blk = pos / FS_BLOCK_SIZE;
        size_t boff = pos % FS_BLOCK_SIZE;
        f->data[node->blocks[blk]][boff] = ((const unsigned char *)buf)[i];
    }
    node->size = (uint32_t)newsize;
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size) {
    if (!valid_image(image)) return -FS_EINVAL;
    fs_image_s *f = img(image);
    fs_inode_s *node = fd_inode(f, fd);
    if (node == NULL) return -FS_EBADF;
    if (size > FS_MAX_FILE_BYTES) return -FS_EFBIG;

    if (size > node->size) {
        int rc = alloc_blocks(f, node, blocks_for(size));
        if (rc != 0) return rc;
        zero_range(f, node, node->size, size);
    } else if (size < node->size) {
        int keep = blocks_for(size);
        for (int i = keep; i < node->nblocks; i++) f->block_used[node->blocks[i]] = 0;
        node->nblocks = (uint16_t)keep;
    }
    node->size = (uint32_t)size;
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st) {
    if (!valid_image(image) || st == NULL) return -FS_EINVAL;
    fs_image_s *f = img(image);
    char comps[FS_MAX_DEPTH][FS_MAX_NAME + 1];
    int n = 0;
    int rc = parse_path(path, comps, &n);
    if (rc != 0) return rc;
    int ino = 0;
    rc = walk(f, comps, n, &ino);
    if (rc != 0) return rc;
    st->type = f->inodes[ino].type;
    st->size = f->inodes[ino].type == FS_DIR ? 0 : f->inodes[ino].size;
    return 0;
}

int fs_free_blocks(void *image) {
    if (!valid_image(image)) return -FS_EINVAL;
    return count_free(img(image));
}
