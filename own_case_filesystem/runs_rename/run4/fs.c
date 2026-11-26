#include "fs.h"

#include <stdint.h>
#include <string.h>

#define FS_MAGIC       0x314D5346u
#define FS_VERSION     1u

#define SB_MAGIC_OFF   0u
#define SB_VERSION_OFF 4u
#define SB_BITMAP_OFF  8u

#define INODE_AREA_OFF 32u
#define INODE_REC_SIZE 80u
#define INODE_TYPE_OFF 0u
#define INODE_SIZE_OFF 4u
#define INODE_BLOCK_OFF 8u

#define DIRENT_AREA_OFF 2048u
#define DIRENT_REC_SIZE 20u
#define DIRENT_NAME_SIZE 16u
#define DIRENT_INODE_OFF 16u

#define DATA_AREA_OFF 4096u
#define BLOCK_NONE    0xFFFFu

typedef struct {
    int used;
    int fd;
    int ino;
    void *image;
} handle_entry;

static handle_entry handles[FS_MAX_OPEN];
static int next_fd;

static uint16_t read_u16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void write_u16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static void write_u32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static int image_ok(const void *image)
{
    const unsigned char *img = (const unsigned char *)image;

    if (img == NULL)
        return 0;
    return read_u32(img + SB_MAGIC_OFF) == FS_MAGIC
        && read_u32(img + SB_VERSION_OFF) == FS_VERSION;
}

static int any_handle_open(void)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (handles[i].used)
            return 1;
    }
    return 0;
}

static int find_handle(const void *image, int fd)
{
    int i;

    if (image == NULL || fd < 0)
        return -1;
    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (handles[i].used && handles[i].fd == fd
            && (const void *)handles[i].image == image) {
            return i;
        }
    }
    return -1;
}

static int inode_is_open(const void *image, int ino)
{
    int i;

    for (i = 0; i < FS_MAX_OPEN; i++) {
        if (handles[i].used && handles[i].ino == ino
            && (const void *)handles[i].image == image) {
            return 1;
        }
    }
    return 0;
}

static int allocate_fd(void)
{
    int fd;
    int i;
    int used;

    for (;;) {
        fd = next_fd;
        if (next_fd == 0x7FFFFFFF)
            next_fd = 0;
        else
            next_fd++;

        used = 0;
        for (i = 0; i < FS_MAX_OPEN; i++) {
            if (handles[i].used && handles[i].fd == fd) {
                used = 1;
                break;
            }
        }
        if (!used)
            return fd;
    }
}

static int block_is_used(const unsigned char *img, int block)
{
    if (block < 0 || block >= FS_MAX_BLOCKS)
        return 1;
    return (int)((img[SB_BITMAP_OFF + (unsigned)(block >> 3)]
                  >> (unsigned)(block & 7)) & 1u);
}

static void block_mark_used(unsigned char *img, int block)
{
    if (block < 0 || block >= FS_MAX_BLOCKS)
        return;
    img[SB_BITMAP_OFF + (unsigned)(block >> 3)]
        = (unsigned char)(img[SB_BITMAP_OFF + (unsigned)(block >> 3)]
                          | (unsigned char)(1u << (unsigned)(block & 7)));
}

static void block_mark_free(unsigned char *img, int block)
{
    if (block < 0 || block >= FS_MAX_BLOCKS)
        return;
    img[SB_BITMAP_OFF + (unsigned)(block >> 3)]
        = (unsigned char)(img[SB_BITMAP_OFF + (unsigned)(block >> 3)]
                          & (unsigned char)~(1u << (unsigned)(block & 7)));
}

static int count_free_blocks(const unsigned char *img)
{
    int block;
    int count = 0;

    for (block = 0; block < FS_MAX_BLOCKS; block++) {
        if (!block_is_used(img, block))
            count++;
    }
    return count;
}

static unsigned char *data_block(unsigned char *img, int block)
{
    return img + DATA_AREA_OFF + (size_t)block * FS_BLOCK_SIZE;
}

static int allocate_block(unsigned char *img)
{
    int block;

    for (block = 0; block < FS_MAX_BLOCKS; block++) {
        if (!block_is_used(img, block)) {
            block_mark_used(img, block);
            memset(data_block(img, block), 0, FS_BLOCK_SIZE);
            return block;
        }
    }
    return -1;
}

static size_t inode_offset(int ino)
{
    return (size_t)INODE_AREA_OFF + (size_t)ino * INODE_REC_SIZE;
}

static int inode_type(const unsigned char *img, int ino)
{
    if (ino < 0 || ino >= FS_MAX_INODES)
        return 0;
    return (int)img[inode_offset(ino) + INODE_TYPE_OFF];
}

static size_t inode_size(const unsigned char *img, int ino)
{
    if (ino < 0 || ino >= FS_MAX_INODES)
        return 0;
    return (size_t)read_u32(img + inode_offset(ino) + INODE_SIZE_OFF);
}

static void inode_set_size(unsigned char *img, int ino, size_t size)
{
    if (ino < 0 || ino >= FS_MAX_INODES)
        return;
    write_u32(img + inode_offset(ino) + INODE_SIZE_OFF, (uint32_t)size);
}

static uint16_t inode_block(const unsigned char *img, int ino, int index)
{
    size_t off;

    if (ino < 0 || ino >= FS_MAX_INODES
        || index < 0 || index >= FS_MAX_FILE_BLOCKS) {
        return BLOCK_NONE;
    }
    off = inode_offset(ino) + INODE_BLOCK_OFF + (size_t)index * 2u;
    return read_u16(img + off);
}

static void inode_set_block(unsigned char *img, int ino, int index,
                            uint16_t block)
{
    size_t off;

    if (ino < 0 || ino >= FS_MAX_INODES
        || index < 0 || index >= FS_MAX_FILE_BLOCKS) {
        return;
    }
    off = inode_offset(ino) + INODE_BLOCK_OFF + (size_t)index * 2u;
    write_u16(img + off, block);
}

static void inode_init(unsigned char *img, int ino, int type)
{
    size_t off;
    int i;

    if (ino < 0 || ino >= FS_MAX_INODES)
        return;
    off = inode_offset(ino);
    memset(img + off, 0, INODE_REC_SIZE);
    img[off + INODE_TYPE_OFF] = (unsigned char)type;
    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++)
        write_u16(img + off + INODE_BLOCK_OFF + (size_t)i * 2u, BLOCK_NONE);
}

static void inode_release(unsigned char *img, int ino)
{
    int i;
    uint16_t block;

    if (ino <= 0 || ino >= FS_MAX_INODES)
        return;
    for (i = 0; i < FS_MAX_FILE_BLOCKS; i++) {
        block = inode_block(img, ino, i);
        if (block < FS_MAX_BLOCKS)
            block_mark_free(img, (int)block);
    }
    inode_init(img, ino, 0);
}

static size_t dirent_offset(int dir_ino, int slot)
{
    return (size_t)DIRENT_AREA_OFF
         + ((size_t)dir_ino * FS_MAX_DIRENTS + (size_t)slot) * DIRENT_REC_SIZE;
}

static int dir_find(const unsigned char *img, int dir_ino,
                    const char *name, size_t name_len,
                    int *target, int *slot_out)
{
    int slot;

    if (dir_ino < 0 || dir_ino >= FS_MAX_INODES
        || name == NULL || name_len == 0 || name_len > FS_MAX_NAME) {
        return -FS_EINVAL;
    }

    for (slot = 0; slot < FS_MAX_DIRENTS; slot++) {
        const unsigned char *ent = img + dirent_offset(dir_ino, slot);
        size_t stored_len = 0;
        int ino;

        if (ent[0] == 0)
            continue;
        while (stored_len < FS_MAX_NAME && ent[stored_len] != 0)
            stored_len++;
        if (stored_len != name_len || memcmp(ent, name, name_len) != 0)
            continue;

        ino = (int)ent[DIRENT_INODE_OFF];
        if (ino < 0 || ino >= FS_MAX_INODES)
            return -FS_EINVAL;
        if (target != NULL)
            *target = ino;
        if (slot_out != NULL)
            *slot_out = slot;
        return 0;
    }
    return -FS_ENOENT;
}

static int dir_count(const unsigned char *img, int dir_ino)
{
    int slot;
    int count = 0;

    if (dir_ino < 0 || dir_ino >= FS_MAX_INODES)
        return 0;
    for (slot = 0; slot < FS_MAX_DIRENTS; slot++) {
        if (img[dirent_offset(dir_ino, slot)] != 0)
            count++;
    }
    return count;
}

static int dir_free_slot(const unsigned char *img, int dir_ino)
{
    int slot;

    if (dir_ino < 0 || dir_ino >= FS_MAX_INODES)
        return -1;
    for (slot = 0; slot < FS_MAX_DIRENTS; slot++) {
        if (img[dirent_offset(dir_ino, slot)] == 0)
            return slot;
    }
    return -1;
}

static void dir_store(unsigned char *img, int dir_ino, int slot,
                      const char *name, size_t name_len, int target)
{
    unsigned char *ent;
    size_t off;

    if (dir_ino < 0 || dir_ino >= FS_MAX_INODES
        || slot < 0 || slot >= FS_MAX_DIRENTS
        || name == NULL || name_len == 0 || name_len > FS_MAX_NAME
        || target < 0 || target >= FS_MAX_INODES) {
        return;
    }

    off = dirent_offset(dir_ino, slot);
    ent = img + off;
    memset(ent, 0, DIRENT_REC_SIZE);
    memmove(ent, name, name_len);
    ent[name_len] = 0;
    ent[DIRENT_INODE_OFF] = (unsigned char)target;
}

static void dir_remove(unsigned char *img, int dir_ino, int slot)
{
    if (dir_ino < 0 || dir_ino >= FS_MAX_INODES
        || slot < 0 || slot >= FS_MAX_DIRENTS) {
        return;
    }
    memset(img + dirent_offset(dir_ino, slot), 0, DIRENT_REC_SIZE);
}

static int dir_has_entry_for(const unsigned char *img, int ino)
{
    int dir;
    int slot;

    for (dir = 0; dir < FS_MAX_INODES; dir++) {
        if (inode_type(img, dir) != FS_DIR)
            continue;
        for (slot = 0; slot < FS_MAX_DIRENTS; slot++) {
            const unsigned char *ent = img + dirent_offset(dir, slot);

            if (ent[0] != 0 && (int)ent[DIRENT_INODE_OFF] == ino)
                return 1;
        }
    }
    return 0;
}

static int find_free_inode(const unsigned char *img)
{
    int ino;

    for (ino = 0; ino < FS_MAX_INODES; ino++) {
        if (inode_type(img, ino) == 0)
            return ino;
    }
    return -1;
}

static int validate_path(const char *path, int *depth_out,
                         const char **last_out, size_t *last_len_out)
{
    size_t len = 0;
    size_t i;
    int depth;
    const char *last = NULL;
    size_t last_len = 0;

    if (path == NULL)
        return -FS_EINVAL;

    while (len <= (size_t)FS_MAX_PATH && path[len] != '\0')
        len++;
    if (len > (size_t)FS_MAX_PATH)
        return -FS_EINVAL;
    if (len == 0 || path[0] != '/')
        return -FS_EINVAL;

    if (len == 1) {
        if (depth_out != NULL)
            *depth_out = 1;
        if (last_out != NULL)
            *last_out = NULL;
        if (last_len_out != NULL)
            *last_len_out = 0;
        return 0;
    }

    depth = 1;
    i = 1;
    while (i < len) {
        size_t start = i;
        size_t comp_len;
        unsigned char c;

        while (i < len && path[i] != '/') {
            c = (unsigned char)path[i];
            if (!((c >= (unsigned char)'A' && c <= (unsigned char)'Z')
                  || (c >= (unsigned char)'a' && c <= (unsigned char)'z')
                  || (c >= (unsigned char)'0' && c <= (unsigned char)'9')
                  || c == (unsigned char)'_' || c == (unsigned char)'-')) {
                return -FS_EINVAL;
            }
            i++;
        }

        comp_len = i - start;
        if (comp_len == 0 || comp_len > FS_MAX_NAME)
            return -FS_EINVAL;

        depth++;
        if (depth > FS_MAX_DEPTH)
            return -FS_EINVAL;
        last = path + start;
        last_len = comp_len;

        if (i < len) {
            i++;
            if (i == len)
                return -FS_EINVAL;
        }
    }

    if (depth_out != NULL)
        *depth_out = depth;
    if (last_out != NULL)
        *last_out = last;
    if (last_len_out != NULL)
        *last_len_out = last_len;
    return 0;
}

static int resolve_parent(const unsigned char *img, const char *path,
                          int forbidden_ino, int *parent_out,
                          const char **name_out, size_t *name_len_out)
{
    const char *last = NULL;
    size_t last_len = 0;
    size_t last_off;
    size_t i;
    int depth;
    int current;
    int ret;

    ret = validate_path(path, &depth, &last, &last_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (last == NULL)
        return -FS_EINVAL;

    last_off = (size_t)(last - path);
    current = 0;
    i = 1;
    while (i < last_off) {
        size_t start = i;
        int target;

        while (path[i] != '/')
            i++;
        ret = dir_find(img, current, path + start, i - start, &target, NULL);
        if (ret < 0)
            return ret;
        if (target == forbidden_ino)
            return -FS_EINVAL;
        if (inode_type(img, target) != FS_DIR)
            return -FS_ENOTDIR;
        current = target;
        i++;
    }

    if (current == forbidden_ino)
        return -FS_EINVAL;

    *parent_out = current;
    *name_out = last;
    *name_len_out = last_len;
    return 0;
}

static int lookup_path(const unsigned char *img, const char *path, int *ino_out)
{
    const char *last = NULL;
    size_t last_len = 0;
    int depth;
    int parent;
    int target;
    int ret;

    ret = validate_path(path, &depth, &last, &last_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (last == NULL) {
        *ino_out = 0;
        return 0;
    }

    ret = resolve_parent(img, path, -1, &parent, &last, &last_len);
    if (ret < 0)
        return ret;
    ret = dir_find(img, parent, last, last_len, &target, NULL);
    if (ret < 0)
        return ret;
    *ino_out = target;
    return 0;
}

static void zero_file_range(unsigned char *img, int ino,
                            size_t off, size_t len)
{
    while (len > 0) {
        size_t block_index = off / FS_BLOCK_SIZE;
        size_t block_off = off % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - block_off;
        uint16_t block = inode_block(img, ino, (int)block_index);

        if (chunk > len)
            chunk = len;
        if (block < FS_MAX_BLOCKS)
            memset(data_block(img, (int)block) + block_off, 0, chunk);
        off += chunk;
        len -= chunk;
    }
}

static void read_file_range(const unsigned char *img, int ino,
                            size_t off, unsigned char *dst, size_t len)
{
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        size_t block_index = pos / FS_BLOCK_SIZE;
        size_t block_off = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - block_off;
        uint16_t block = inode_block(img, ino, (int)block_index);

        if (chunk > len - done)
            chunk = len - done;
        if (block < FS_MAX_BLOCKS) {
            memcpy(dst + done, data_block((unsigned char *)img, (int)block)
                                + block_off, chunk);
        } else {
            memset(dst + done, 0, chunk);
        }
        done += chunk;
    }
}

static void write_file_range(unsigned char *img, int ino, size_t off,
                             const unsigned char *src, size_t len)
{
    size_t done = 0;

    while (done < len) {
        size_t pos = off + done;
        size_t block_index = pos / FS_BLOCK_SIZE;
        size_t block_off = pos % FS_BLOCK_SIZE;
        size_t chunk = FS_BLOCK_SIZE - block_off;
        uint16_t block = inode_block(img, ino, (int)block_index);

        if (chunk > len - done)
            chunk = len - done;
        if (block < FS_MAX_BLOCKS)
            memmove(data_block(img, (int)block) + block_off, src + done, chunk);
        done += chunk;
    }
}

static int make_node(void *image, const char *path, int type)
{
    unsigned char *img = (unsigned char *)image;
    const char *name = NULL;
    size_t name_len = 0;
    int depth;
    int parent;
    int existing;
    int slot;
    int ino;
    int ret;

    if (!image_ok(image))
        return -FS_EINVAL;

    ret = validate_path(path, &depth, &name, &name_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (name == NULL)
        return -FS_EEXIST;

    ret = resolve_parent(img, path, -1, &parent, &name, &name_len);
    if (ret < 0)
        return ret;

    ret = dir_find(img, parent, name, name_len, &existing, NULL);
    if (ret == 0)
        return -FS_EEXIST;
    if (ret != -FS_ENOENT)
        return ret;

    slot = dir_free_slot(img, parent);
    ino = find_free_inode(img);
    if (slot < 0 || ino < 0)
        return -FS_ENOSPC;

    inode_init(img, ino, type);
    dir_store(img, parent, slot, name, name_len, ino);
    return 0;
}

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    unsigned char *img;
    int i;

    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;

    img = (unsigned char *)image;
    memset(img, 0, FS_IMAGE_SIZE);
    write_u32(img + SB_MAGIC_OFF, FS_MAGIC);
    write_u32(img + SB_VERSION_OFF, FS_VERSION);

    for (i = 0; i < FS_MAX_INODES; i++)
        inode_init(img, i, 0);
    img[inode_offset(0) + INODE_TYPE_OFF] = (unsigned char)FS_DIR;

    next_fd = 0;
    return 0;
}

int fs_mount(void *image, size_t len)
{
    if (image == NULL || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    if (!image_ok(image))
        return -FS_EINVAL;
    return 0;
}

int fs_unmount(void *image)
{
    if (image == NULL)
        return -FS_EINVAL;
    if (any_handle_open())
        return -FS_EBUSY;
    if (!image_ok(image))
        return -FS_EINVAL;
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
    unsigned char *img = (unsigned char *)image;
    const char *name = NULL;
    size_t name_len = 0;
    int depth;
    int parent;
    int target;
    int slot;
    int type;
    int ret;

    if (!image_ok(image))
        return -FS_EINVAL;

    ret = validate_path(path, &depth, &name, &name_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (name == NULL)
        return -FS_EISDIR;

    ret = resolve_parent(img, path, -1, &parent, &name, &name_len);
    if (ret < 0)
        return ret;
    ret = dir_find(img, parent, name, name_len, &target, &slot);
    if (ret < 0)
        return ret;

    type = inode_type(img, target);
    if (type == FS_DIR)
        return -FS_EISDIR;
    if (type != FS_FILE)
        return -FS_EINVAL;

    dir_remove(img, parent, slot);
    if (!inode_is_open(image, target))
        inode_release(img, target);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    const char *name = NULL;
    size_t name_len = 0;
    int depth;
    int parent;
    int target;
    int slot;
    int type;
    int ret;

    if (!image_ok(image))
        return -FS_EINVAL;

    ret = validate_path(path, &depth, &name, &name_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (name == NULL)
        return -FS_EINVAL;

    ret = resolve_parent(img, path, -1, &parent, &name, &name_len);
    if (ret < 0)
        return ret;
    ret = dir_find(img, parent, name, name_len, &target, &slot);
    if (ret < 0)
        return ret;

    type = inode_type(img, target);
    if (type == FS_FILE)
        return -FS_ENOTDIR;
    if (type != FS_DIR)
        return -FS_EINVAL;
    if (dir_count(img, target) != 0)
        return -FS_ENOTEMPTY;

    dir_remove(img, parent, slot);
    inode_release(img, target);
    return 0;
}

int fs_open(void *image, const char *path)
{
    unsigned char *img = (unsigned char *)image;
    int ino;
    int type;
    int slot;
    int fd;
    int ret;

    if (!image_ok(image))
        return -FS_EINVAL;

    ret = lookup_path(img, path, &ino);
    if (ret < 0)
        return ret;

    type = inode_type(img, ino);
    if (type == FS_DIR)
        return -FS_EISDIR;
    if (type != FS_FILE)
        return -FS_EINVAL;

    slot = -1;
    for (fd = 0; fd < FS_MAX_OPEN; fd++) {
        if (!handles[fd].used) {
            slot = fd;
            break;
        }
    }
    if (slot < 0)
        return -FS_EMFILE;

    fd = allocate_fd();
    handles[slot].used = 1;
    handles[slot].fd = fd;
    handles[slot].ino = ino;
    handles[slot].image = image;
    return fd;
}

int fs_close(void *image, int fd)
{
    unsigned char *img = (unsigned char *)image;
    int slot;
    int ino;

    slot = find_handle(image, fd);
    if (slot < 0)
        return -FS_EBADF;

    ino = handles[slot].ino;
    handles[slot].used = 0;
    handles[slot].fd = -1;
    handles[slot].ino = -1;
    handles[slot].image = NULL;

    if (ino > 0 && ino < FS_MAX_INODES
        && !inode_is_open(image, ino)
        && !dir_has_entry_for(img, ino)) {
        inode_release(img, ino);
    }
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    unsigned char *img = (unsigned char *)image;
    size_t file_size;
    size_t count;
    int slot;
    int ino;

    slot = find_handle(image, fd);
    if (slot < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;

    ino = handles[slot].ino;
    if (inode_type(img, ino) != FS_FILE)
        return -FS_EBADF;

    file_size = inode_size(img, ino);
    if (off >= file_size)
        return 0;

    count = file_size - off;
    if (count > len)
        count = len;
    read_file_range(img, ino, off, (unsigned char *)buf, count);
    return (long)count;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    unsigned char tmp[FS_MAX_FILE_BYTES];
    unsigned char *img = (unsigned char *)image;
    size_t old_size;
    size_t final_size;
    size_t old_blocks;
    size_t new_blocks;
    size_t need;
    size_t i;
    int slot;
    int ino;

    slot = find_handle(image, fd);
    if (slot < 0)
        return -FS_EBADF;
    if (len == 0)
        return 0;
    if (buf == NULL)
        return -FS_EINVAL;
    if (off > FS_MAX_FILE_BYTES || len > (size_t)FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;

    ino = handles[slot].ino;
    if (inode_type(img, ino) != FS_FILE)
        return -FS_EBADF;

    memmove(tmp, buf, len);

    old_size = inode_size(img, ino);
    final_size = off + len;
    if (final_size < old_size)
        final_size = old_size;

    old_blocks = (old_size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
    new_blocks = (final_size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;

    if (new_blocks > old_blocks) {
        need = new_blocks - old_blocks;
        if ((size_t)count_free_blocks(img) < need)
            return -FS_ENOSPC;
        for (i = old_blocks; i < new_blocks; i++) {
            if (inode_block(img, ino, (int)i) == BLOCK_NONE) {
                int block = allocate_block(img);

                if (block < 0)
                    return -FS_ENOSPC;
                inode_set_block(img, ino, (int)i, (uint16_t)block);
            }
        }
    }

    if (final_size > old_size) {
        if (off > old_size)
            zero_file_range(img, ino, old_size, off - old_size);
        inode_set_size(img, ino, final_size);
    }

    write_file_range(img, ino, off, tmp, len);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    unsigned char *img = (unsigned char *)image;
    size_t old_size;
    size_t old_blocks;
    size_t new_blocks;
    size_t need;
    size_t i;
    int slot;
    int ino;

    slot = find_handle(image, fd);
    if (slot < 0)
        return -FS_EBADF;

    ino = handles[slot].ino;
    if (inode_type(img, ino) != FS_FILE)
        return -FS_EBADF;
    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;

    old_size = inode_size(img, ino);
    if (size == old_size)
        return 0;

    old_blocks = (old_size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
    new_blocks = (size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;

    if (size > old_size) {
        need = new_blocks - old_blocks;
        if ((size_t)count_free_blocks(img) < need)
            return -FS_ENOSPC;
        for (i = old_blocks; i < new_blocks; i++) {
            if (inode_block(img, ino, (int)i) == BLOCK_NONE) {
                int block = allocate_block(img);

                if (block < 0)
                    return -FS_ENOSPC;
                inode_set_block(img, ino, (int)i, (uint16_t)block);
            }
        }
        zero_file_range(img, ino, old_size, size - old_size);
        inode_set_size(img, ino, size);
    } else {
        for (i = new_blocks; i < old_blocks; i++) {
            uint16_t block = inode_block(img, ino, (int)i);

            if (block < FS_MAX_BLOCKS)
                block_mark_free(img, (int)block);
            inode_set_block(img, ino, (int)i, BLOCK_NONE);
        }
        inode_set_size(img, ino, size);
    }
    return 0;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    unsigned char *img = (unsigned char *)image;
    const char *old_name = NULL;
    const char *new_name = NULL;
    size_t old_name_len = 0;
    size_t new_name_len = 0;
    int depth;
    int old_parent;
    int new_parent;
    int old_ino;
    int new_ino;
    int old_slot;
    int type;
    int target_slot;
    int ret;

    if (!image_ok(image))
        return -FS_EINVAL;

    ret = validate_path(oldpath, &depth, &old_name, &old_name_len);
    if (ret < 0)
        return ret;
    (void)depth;
    ret = validate_path(newpath, &depth, &new_name, &new_name_len);
    if (ret < 0)
        return ret;
    (void)depth;
    if (old_name == NULL || new_name == NULL)
        return -FS_EINVAL;

    ret = resolve_parent(img, oldpath, -1, &old_parent,
                         &old_name, &old_name_len);
    if (ret < 0)
        return ret;
    ret = dir_find(img, old_parent, old_name, old_name_len,
                   &old_ino, &old_slot);
    if (ret < 0)
        return ret;

    type = inode_type(img, old_ino);
    if (type != FS_FILE && type != FS_DIR)
        return -FS_EINVAL;

    ret = resolve_parent(img, newpath, type == FS_DIR ? old_ino : -1,
                         &new_parent, &new_name, &new_name_len);
    if (ret < 0)
        return ret;

    ret = dir_find(img, new_parent, new_name, new_name_len, &new_ino, NULL);
    if (ret == 0) {
        if (new_parent == old_parent && new_ino == old_ino)
            return 0;
        return -FS_EEXIST;
    }
    if (ret != -FS_ENOENT)
        return ret;

    if (old_parent == new_parent) {
        target_slot = old_slot;
    } else {
        target_slot = dir_free_slot(img, new_parent);
        if (target_slot < 0)
            return -FS_ENOSPC;
    }

    dir_remove(img, old_parent, old_slot);
    dir_store(img, new_parent, target_slot, new_name, new_name_len, old_ino);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    unsigned char *img = (unsigned char *)image;
    int ino;
    int type;
    int ret;

    if (!image_ok(image) || st == NULL)
        return -FS_EINVAL;

    ret = lookup_path(img, path, &ino);
    if (ret < 0)
        return ret;

    type = inode_type(img, ino);
    if (type != FS_FILE && type != FS_DIR)
        return -FS_EINVAL;

    st->type = type;
    st->size = (type == FS_FILE) ? inode_size(img, ino) : 0;
    return 0;
}

int fs_free_blocks(void *image)
{
    if (!image_ok(image))
        return -FS_EINVAL;
    return count_free_blocks((const unsigned char *)image);
}
