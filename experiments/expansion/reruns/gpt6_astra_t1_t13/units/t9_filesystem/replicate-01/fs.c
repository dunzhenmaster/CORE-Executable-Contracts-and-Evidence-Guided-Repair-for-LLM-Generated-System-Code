#include "fs.h"

#include <stdint.h>
#include <string.h>

#define FS_NONE 255u

typedef struct {
    uint32_t size;
    uint8_t type;
    uint8_t linked;
    uint8_t parent;
    char name[FS_MAX_NAME + 1];
    uint8_t blocks[FS_MAX_FILE_BLOCKS];
} Node;

typedef struct {
    unsigned char magic[8];
    Node nodes[FS_MAX_INODES];
    int32_t handles[FS_MAX_OPEN];
    uint8_t allocated[FS_MAX_BLOCKS];
    unsigned char data[FS_MAX_BLOCKS][FS_BLOCK_SIZE];
} State;

typedef struct {
    unsigned count;
    char names[FS_MAX_DEPTH - 1][FS_MAX_NAME + 1];
} Path;

static const unsigned char magic_bytes[8] = {
    'T', 'I', 'N', 'Y', 'F', 'S', '1', 0
};

_Static_assert(sizeof(State) <= FS_IMAGE_SIZE, "image metadata does not fit");

static int name_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static size_t block_count(size_t size)
{
    return (size + FS_BLOCK_SIZE - 1) / FS_BLOCK_SIZE;
}

static int child_count(const State *s, int parent)
{
    int count = 0;
    int i;
    for (i = 1; i < FS_MAX_INODES; ++i)
        if (s->nodes[i].type && s->nodes[i].linked &&
            s->nodes[i].parent == parent)
            ++count;
    return count;
}

/* Metadata is copied rather than cast, so image alignment is unrestricted.
 * The temporary copy also makes failed mutations transactional. */
static int state_valid(const State *s)
{
    unsigned char seen[FS_MAX_BLOCKS] = {0};
    unsigned char refs[FS_MAX_INODES] = {0};
    int i, j;

    if (memcmp(s->magic, magic_bytes, sizeof magic_bytes) != 0)
        return 0;
    if (s->nodes[0].type != FS_DIR || !s->nodes[0].linked ||
        s->nodes[0].parent != FS_NONE || s->nodes[0].name[0] != '\0')
        return 0;

    for (i = 0; i < FS_MAX_OPEN; ++i) {
        int n = s->handles[i];
        if (n == -1)
            continue;
        if (n <= 0 || n >= FS_MAX_INODES || s->nodes[n].type != FS_FILE)
            return 0;
        ++refs[n];
    }

    for (i = 0; i < FS_MAX_INODES; ++i) {
        const Node *n = &s->nodes[i];
        size_t used, k;
        if (n->type == 0)
            continue;
        if ((n->type != FS_FILE && n->type != FS_DIR) ||
            n->linked > 1 || n->size > FS_MAX_FILE_BYTES ||
            (n->type == FS_DIR && n->size != 0))
            return 0;
        if (i > 0 && n->linked) {
            unsigned length = 0;
            int cur = i;
            unsigned depth = 1;
            if (n->parent >= FS_MAX_INODES ||
                s->nodes[n->parent].type != FS_DIR ||
                !s->nodes[n->parent].linked)
                return 0;
            while (length <= FS_MAX_NAME && n->name[length] != '\0') {
                if (!name_char((unsigned char)n->name[length]))
                    return 0;
                ++length;
            }
            if (length == 0 || length > FS_MAX_NAME)
                return 0;
            for (j = 1; j < i; ++j)
                if (s->nodes[j].type && s->nodes[j].linked &&
                    s->nodes[j].parent == n->parent &&
                    strcmp(s->nodes[j].name, n->name) == 0)
                    return 0;
            while (cur != 0) {
                unsigned parent = s->nodes[cur].parent;
                if (parent >= FS_MAX_INODES ||
                    s->nodes[parent].type != FS_DIR ||
                    !s->nodes[parent].linked || ++depth > FS_MAX_DEPTH)
                    return 0;
                cur = (int)parent;
            }
        } else if (i > 0) {
            if (n->type != FS_FILE || n->parent != FS_NONE ||
                n->name[0] != '\0' || refs[i] == 0)
                return 0;
        }
        if (n->type == FS_DIR && child_count(s, i) > FS_MAX_DIRENTS)
            return 0;
        used = block_count(n->size);
        for (k = 0; k < FS_MAX_FILE_BLOCKS; ++k) {
            unsigned b = n->blocks[k];
            if (k < used) {
                if (b >= FS_MAX_BLOCKS || seen[b] || s->allocated[b] != 1)
                    return 0;
                seen[b] = 1;
            } else if (b != FS_NONE) {
                return 0;
            }
        }
    }
    for (i = 0; i < FS_MAX_BLOCKS; ++i)
        if (s->allocated[i] != seen[i])
            return 0;
    return 1;
}

static int load_state(void *image, State *s)
{
    if (!image)
        return -FS_EINVAL;
    memcpy(s, image, sizeof *s);
    return state_valid(s) ? 0 : -FS_EINVAL;
}

static void save_state(void *image, const State *s)
{
    memcpy(image, s, sizeof *s);
}

static int parse_path(const char *path, Path *p)
{
    size_t length, pos;
    memset(p, 0, sizeof *p);
    if (!path || path[0] != '/')
        return -FS_EINVAL;
    for (length = 0; length <= FS_MAX_PATH && path[length]; ++length)
        ;
    if (length > FS_MAX_PATH)
        return -FS_EINVAL;
    if (length == 1)
        return 0;
    if (path[length - 1] == '/')
        return -FS_EINVAL;
    pos = 1;
    while (pos < length) {
        size_t count = 0;
        if (p->count >= FS_MAX_DEPTH - 1)
            return -FS_EINVAL;
        while (pos < length && path[pos] != '/') {
            if (count >= FS_MAX_NAME ||
                !name_char((unsigned char)path[pos]))
                return -FS_EINVAL;
            p->names[p->count][count++] = path[pos++];
        }
        if (count == 0)
            return -FS_EINVAL;
        ++p->count;
        if (pos < length)
            ++pos;
    }
    return 0;
}

static int find_child(const State *s, int parent, const char *name)
{
    int i;
    for (i = 1; i < FS_MAX_INODES; ++i)
        if (s->nodes[i].type && s->nodes[i].linked &&
            s->nodes[i].parent == parent &&
            strcmp(s->nodes[i].name, name) == 0)
            return i;
    return -FS_ENOENT;
}

static int lookup(const State *s, const Path *p, unsigned count)
{
    int cur = 0;
    unsigned i;
    for (i = 0; i < count; ++i) {
        if (s->nodes[cur].type != FS_DIR)
            return -FS_ENOTDIR;
        cur = find_child(s, cur, p->names[i]);
        if (cur < 0)
            return cur;
    }
    return cur;
}

static int resolve(const State *s, const char *path)
{
    Path p;
    int rc = parse_path(path, &p);
    return rc < 0 ? rc : lookup(s, &p, p.count);
}

static int handle_node(const State *s, int fd)
{
    if (fd < 0 || fd >= FS_MAX_OPEN || s->handles[fd] < 0)
        return -FS_EBADF;
    return s->handles[fd];
}

static int open_count(const State *s, int inode)
{
    int i, count = 0;
    for (i = 0; i < FS_MAX_OPEN; ++i)
        if (s->handles[i] == inode)
            ++count;
    return count;
}

static int available_blocks(const State *s)
{
    int i, count = 0;
    for (i = 0; i < FS_MAX_BLOCKS; ++i)
        if (!s->allocated[i])
            ++count;
    return count;
}

static void zero_range(State *s, const Node *n, size_t start, size_t end)
{
    while (start < end) {
        size_t within = start % FS_BLOCK_SIZE;
        size_t take = FS_BLOCK_SIZE - within;
        if (take > end - start)
            take = end - start;
        memset(s->data[n->blocks[start / FS_BLOCK_SIZE]] + within, 0, take);
        start += take;
    }
}

static int resize_file(State *s, Node *n, size_t size)
{
    size_t old_size = n->size;
    size_t old_blocks = block_count(old_size);
    size_t new_blocks = block_count(size);
    size_t i;

    if (new_blocks > old_blocks &&
        new_blocks - old_blocks > (size_t)available_blocks(s))
        return -FS_ENOSPC;

    for (i = old_blocks; i < new_blocks; ++i) {
        int b;
        for (b = 0; b < FS_MAX_BLOCKS; ++b)
            if (!s->allocated[b])
                break;
        s->allocated[b] = 1;
        n->blocks[i] = (uint8_t)b;
        memset(s->data[b], 0, FS_BLOCK_SIZE);
    }

    if (size > old_size)
        zero_range(s, n, old_size, size);
    else if (size < old_size && new_blocks)
        zero_range(s, n, size, new_blocks * FS_BLOCK_SIZE);

    for (i = new_blocks; i < old_blocks; ++i) {
        unsigned b = n->blocks[i];
        s->allocated[b] = 0;
        memset(s->data[b], 0, FS_BLOCK_SIZE);
        n->blocks[i] = FS_NONE;
    }
    n->size = (uint32_t)size;
    return 0;
}

static void release_node(State *s, int inode)
{
    Node *n = &s->nodes[inode];
    size_t i, count = block_count(n->size);
    for (i = 0; i < count; ++i) {
        unsigned b = n->blocks[i];
        s->allocated[b] = 0;
        memset(s->data[b], 0, FS_BLOCK_SIZE);
    }
    memset(n, 0, sizeof *n);
}

size_t fs_image_size(void)
{
    return FS_IMAGE_SIZE;
}

int fs_format(void *image, size_t len)
{
    State s;
    int i;
    if (!image || len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    memset(&s, 0, sizeof s);
    memcpy(s.magic, magic_bytes, sizeof magic_bytes);
    s.nodes[0].type = FS_DIR;
    s.nodes[0].linked = 1;
    s.nodes[0].parent = FS_NONE;
    memset(s.nodes[0].blocks, FS_NONE, sizeof s.nodes[0].blocks);
    for (i = 0; i < FS_MAX_OPEN; ++i)
        s.handles[i] = -1;
    memset(image, 0, len);
    save_state(image, &s);
    return 0;
}

int fs_mount(void *image, size_t len)
{
    State s;
    int i, rc;
    if (len != FS_IMAGE_SIZE)
        return -FS_EINVAL;
    rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    for (i = 0; i < FS_MAX_OPEN; ++i)
        if (s.handles[i] != -1)
            return -FS_EBUSY;
    return 0;
}

int fs_unmount(void *image)
{
    return fs_mount(image, FS_IMAGE_SIZE);
}

static int create_node(void *image, const char *path, int type)
{
    State s;
    Path p;
    Node *n;
    int parent, inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    rc = parse_path(path, &p);
    if (rc < 0)
        return rc;
    if (p.count == 0)
        return -FS_EEXIST;
    parent = lookup(&s, &p, p.count - 1);
    if (parent < 0)
        return parent;
    if (s.nodes[parent].type != FS_DIR)
        return -FS_ENOTDIR;
    if (find_child(&s, parent, p.names[p.count - 1]) >= 0)
        return -FS_EEXIST;
    if (child_count(&s, parent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;
    for (inode = 1; inode < FS_MAX_INODES; ++inode)
        if (!s.nodes[inode].type)
            break;
    if (inode == FS_MAX_INODES)
        return -FS_ENOSPC;
    n = &s.nodes[inode];
    memset(n, 0, sizeof *n);
    n->type = (uint8_t)type;
    n->linked = 1;
    n->parent = (uint8_t)parent;
    memcpy(n->name, p.names[p.count - 1], sizeof n->name);
    memset(n->blocks, FS_NONE, sizeof n->blocks);
    save_state(image, &s);
    return 0;
}

int fs_mkdir(void *image, const char *path)
{
    return create_node(image, path, FS_DIR);
}

int fs_create(void *image, const char *path)
{
    return create_node(image, path, FS_FILE);
}

int fs_unlink(void *image, const char *path)
{
    State s;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = resolve(&s, path);
    if (inode < 0)
        return inode;
    if (s.nodes[inode].type != FS_FILE)
        return -FS_EISDIR;
    if (open_count(&s, inode)) {
        s.nodes[inode].linked = 0;
        s.nodes[inode].parent = FS_NONE;
        memset(s.nodes[inode].name, 0, sizeof s.nodes[inode].name);
    } else {
        release_node(&s, inode);
    }
    save_state(image, &s);
    return 0;
}

int fs_rmdir(void *image, const char *path)
{
    State s;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = resolve(&s, path);
    if (inode < 0)
        return inode;
    if (s.nodes[inode].type != FS_DIR)
        return -FS_ENOTDIR;
    if (inode == 0)
        return -FS_EINVAL;
    if (child_count(&s, inode))
        return -FS_ENOTEMPTY;
    release_node(&s, inode);
    save_state(image, &s);
    return 0;
}

int fs_open(void *image, const char *path)
{
    State s;
    int inode, fd, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = resolve(&s, path);
    if (inode < 0)
        return inode;
    if (s.nodes[inode].type != FS_FILE)
        return -FS_EISDIR;
    for (fd = 0; fd < FS_MAX_OPEN; ++fd)
        if (s.handles[fd] == -1)
            break;
    if (fd == FS_MAX_OPEN)
        return -FS_EMFILE;
    s.handles[fd] = inode;
    save_state(image, &s);
    return fd;
}

int fs_close(void *image, int fd)
{
    State s;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = handle_node(&s, fd);
    if (inode < 0)
        return inode;
    s.handles[fd] = -1;
    if (!s.nodes[inode].linked && !open_count(&s, inode))
        release_node(&s, inode);
    save_state(image, &s);
    return 0;
}

long fs_read(void *image, int fd, void *buf, size_t len, size_t off)
{
    State s;
    const Node *n;
    unsigned char *out = buf;
    size_t count, done = 0;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = handle_node(&s, fd);
    if (inode < 0)
        return inode;
    if (!len)
        return 0;
    if (!buf)
        return -FS_EINVAL;
    n = &s.nodes[inode];
    if (off >= n->size)
        return 0;
    count = n->size - off;
    if (count > len)
        count = len;
    while (done < count) {
        size_t pos = off + done;
        size_t within = pos % FS_BLOCK_SIZE;
        size_t take = FS_BLOCK_SIZE - within;
        if (take > count - done)
            take = count - done;
        memcpy(out + done, s.data[n->blocks[pos / FS_BLOCK_SIZE]] + within, take);
        done += take;
    }
    return (long)count;
}

long fs_write(void *image, int fd, const void *buf, size_t len, size_t off)
{
    State s;
    Node *n;
    const unsigned char *in = buf;
    size_t end, done = 0;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = handle_node(&s, fd);
    if (inode < 0)
        return inode;
    if (!len)
        return 0;
    if (!buf)
        return -FS_EINVAL;
    if (off > FS_MAX_FILE_BYTES || len > FS_MAX_FILE_BYTES - off)
        return -FS_EFBIG;
    n = &s.nodes[inode];
    end = off + len;
    if (end > n->size) {
        rc = resize_file(&s, n, end);
        if (rc < 0)
            return rc;
    }
    while (done < len) {
        size_t pos = off + done;
        size_t within = pos % FS_BLOCK_SIZE;
        size_t take = FS_BLOCK_SIZE - within;
        if (take > len - done)
            take = len - done;
        memcpy(s.data[n->blocks[pos / FS_BLOCK_SIZE]] + within, in + done, take);
        done += take;
    }
    save_state(image, &s);
    return (long)len;
}

int fs_truncate(void *image, int fd, size_t size)
{
    State s;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    inode = handle_node(&s, fd);
    if (inode < 0)
        return inode;
    if (size > FS_MAX_FILE_BYTES)
        return -FS_EFBIG;
    rc = resize_file(&s, &s.nodes[inode], size);
    if (rc < 0)
        return rc;
    save_state(image, &s);
    return 0;
}

/* Return the distance to ancestor, or -1 if it is outside that subtree. */
static int distance_to(const State *s, int inode, int ancestor)
{
    int steps = 0;
    while (inode != ancestor) {
        if (inode == 0 || !s->nodes[inode].linked ||
            s->nodes[inode].parent == FS_NONE)
            return -1;
        inode = s->nodes[inode].parent;
        ++steps;
    }
    return steps;
}

int fs_rename(void *image, const char *oldpath, const char *newpath)
{
    State s;
    Path oldp, newp;
    int inode, parent, dest, i, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    rc = parse_path(oldpath, &oldp);
    if (rc < 0)
        return rc;
    rc = parse_path(newpath, &newp);
    if (rc < 0)
        return rc;
    if (!oldp.count || !newp.count)
        return -FS_EINVAL;
    inode = lookup(&s, &oldp, oldp.count);
    if (inode < 0)
        return inode;
    parent = lookup(&s, &newp, newp.count - 1);
    if (parent < 0)
        return parent;
    if (s.nodes[parent].type != FS_DIR)
        return -FS_ENOTDIR;
    dest = find_child(&s, parent, newp.names[newp.count - 1]);
    if (dest == inode)
        return 0;
    if (dest >= 0)
        return -FS_EEXIST;
    if (distance_to(&s, parent, inode) >= 0)
        return -FS_EINVAL;
    for (i = 1; i < FS_MAX_INODES; ++i) {
        int distance;
        if (!s.nodes[i].type || !s.nodes[i].linked)
            continue;
        distance = distance_to(&s, i, inode);
        if (distance >= 0 &&
            newp.count + 1u + (unsigned)distance > FS_MAX_DEPTH)
            return -FS_EINVAL;
    }
    if (parent != s.nodes[inode].parent &&
        child_count(&s, parent) >= FS_MAX_DIRENTS)
        return -FS_ENOSPC;
    s.nodes[inode].parent = (uint8_t)parent;
    memcpy(s.nodes[inode].name, newp.names[newp.count - 1],
           sizeof s.nodes[inode].name);
    save_state(image, &s);
    return 0;
}

int fs_stat(void *image, const char *path, fs_info *st)
{
    State s;
    int inode, rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    if (!st)
        return -FS_EINVAL;
    inode = resolve(&s, path);
    if (inode < 0)
        return inode;
    st->type = s.nodes[inode].type;
    st->size = s.nodes[inode].size;
    return 0;
}

int fs_free_blocks(void *image)
{
    State s;
    int rc = load_state(image, &s);
    if (rc < 0)
        return rc;
    return available_blocks(&s);
}
