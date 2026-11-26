#include <stdio.h>
#include <string.h>

#include "../task/fs.h"

static unsigned char image[FS_IMAGE_SIZE] __attribute__((aligned(8)));
static char why[200];

static int fail(const char *msg) {
    snprintf(why, sizeof why, "%s", msg);
    return 0;
}

#define CHECK(cond, msg) do { if (!(cond)) return fail(msg); } while (0)

static int fresh(void) {
    memset(image, 0, FS_IMAGE_SIZE);
    if (fs_format(image, FS_IMAGE_SIZE) != 0) return 0;
    if (fs_mount(image, FS_IMAGE_SIZE) != 0) return 0;
    return 1;
}

static int mkfile(const char *path, const char *data, size_t len) {
    int fd;
    if (fs_create(image, path) != 0) return 0;
    fd = fs_open(image, path);
    if (fd < 0) return 0;
    if (fs_write(image, fd, data, len, 0) != (long)len) return 0;
    return fs_close(image, fd) == 0;
}

static int read_all(const char *path, char *buf, size_t cap, size_t *got) {
    int fd = fs_open(image, path);
    long n;
    if (fd < 0) return 0;
    n = fs_read(image, fd, buf, cap, 0);
    if (n < 0) return 0;
    *got = (size_t)n;
    return fs_close(image, fd) == 0;
}

static int test_basic_namespace(void) {
    fs_info st;
    int fd;
    char buf[16];

    CHECK(fs_image_size() == FS_IMAGE_SIZE, "fs_image_size mismatch");
    CHECK(fresh(), "format/mount failed");
    CHECK(fs_stat(image, "/", &st) == 0, "stat root failed");
    CHECK(st.type == FS_DIR && st.size == 0, "root is not an empty directory");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "fresh image does not report all blocks free");

    CHECK(fs_mkdir(image, "/a") == 0, "mkdir /a");
    CHECK(fs_mkdir(image, "/a/b") == 0, "mkdir /a/b");
    CHECK(fs_create(image, "/a/b/f") == 0, "create /a/b/f");
    CHECK(fs_stat(image, "/a/b/f", &st) == 0 && st.type == FS_FILE && st.size == 0,
          "new file type/size");

    fd = fs_open(image, "/a/b/f");
    CHECK(fd >= 0, "open /a/b/f");
    CHECK(fs_write(image, fd, "HELLO", 5, 0) == 5, "write 5 bytes");
    CHECK(fs_stat(image, "/a/b/f", &st) == 0 && st.size == 5, "size after write");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "one block allocated");
    memset(buf, 0, sizeof buf);
    CHECK(fs_read(image, fd, buf, sizeof buf, 0) == 5, "read back count");
    CHECK(memcmp(buf, "HELLO", 5) == 0, "read back content");
    CHECK(fs_close(image, fd) == 0, "close file");

    CHECK(fs_unlink(image, "/a/b/f") == 0, "unlink /a/b/f");
    CHECK(fs_stat(image, "/a/b/f", &st) == -FS_ENOENT, "file still visible after unlink");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "unlink did not free the block");
    CHECK(fs_rmdir(image, "/a") == -FS_ENOTEMPTY, "rmdir non-empty accepted");
    CHECK(fs_rmdir(image, "/a/b") == 0, "rmdir /a/b");
    CHECK(fs_rmdir(image, "/a") == 0, "rmdir /a");
    CHECK(fs_stat(image, "/a", &st) == -FS_ENOENT, "directory still visible after rmdir");

    CHECK(fs_create(image, "/file") == 0, "create /file");
    fd = fs_open(image, "/file");
    CHECK(fd >= 0, "open /file");
    CHECK(fs_write(image, fd, "0123456789", 10, 100) == 10, "write across blocks");
    CHECK(fs_stat(image, "/file", &st) == 0 && st.size == 110, "size after gap write");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 2, "gap write block count");
    CHECK(fs_close(image, fd) == 0, "close /file");
    return 1;
}

static int test_path_and_error_codes(void) {
    fs_info st;
    char longname[19];
    int fd;

    CHECK(fresh(), "format/mount failed");

    CHECK(fs_stat(image, NULL, &st) == -FS_EINVAL, "NULL path accepted");
    CHECK(fs_stat(image, "", &st) == -FS_EINVAL, "empty path accepted");
    CHECK(fs_stat(image, "a", &st) == -FS_EINVAL, "relative path accepted");
    CHECK(fs_stat(image, "/a/", &st) == -FS_EINVAL, "trailing slash accepted");
    CHECK(fs_stat(image, "//a", &st) == -FS_EINVAL, "double leading slash accepted");
    CHECK(fs_stat(image, "/a//b", &st) == -FS_EINVAL, "empty component accepted");
    CHECK(fs_stat(image, "/a.b", &st) == -FS_EINVAL, "dot accepted");
    CHECK(fs_stat(image, "/a b", &st) == -FS_EINVAL, "space accepted");
    CHECK(fs_stat(image, "/a/b/c/d", &st) == -FS_EINVAL, "too many components accepted");
    memset(longname, 'a', sizeof longname);
    longname[0] = '/';
    longname[17] = '\0';
    CHECK(fs_stat(image, longname, &st) == -FS_EINVAL, "16-char component accepted");
    longname[16] = '\0';
    CHECK(fs_mkdir(image, longname) == 0, "15-char component rejected");
    CHECK(fs_stat(image, "/", NULL) == -FS_EINVAL, "NULL stat buffer accepted");

    CHECK(fs_stat(image, "/missing", &st) == -FS_ENOENT, "missing path not ENOENT");
    CHECK(fs_unlink(image, "/missing") == -FS_ENOENT, "unlink missing not ENOENT");
    CHECK(fs_rmdir(image, "/missing") == -FS_ENOENT, "rmdir missing not ENOENT");
    CHECK(fs_open(image, "/missing") == -FS_ENOENT, "open missing not ENOENT");

    CHECK(fs_mkdir(image, "/d") == 0, "mkdir /d");
    CHECK(fs_create(image, "/d/f") == 0, "create /d/f");
    CHECK(fs_open(image, "/d") == -FS_EISDIR, "open directory accepted");
    CHECK(fs_create(image, "/d") == -FS_EEXIST, "create over directory accepted");
    CHECK(fs_mkdir(image, "/d") == -FS_EEXIST, "mkdir over directory accepted");
    CHECK(fs_mkdir(image, "/") == -FS_EEXIST, "mkdir / accepted");
    CHECK(fs_unlink(image, "/d") == -FS_EISDIR, "unlink directory accepted");
    CHECK(fs_rmdir(image, "/d/f") == -FS_ENOTDIR, "rmdir file accepted");
    CHECK(fs_rmdir(image, "/") < 0, "rmdir / was accepted");
    CHECK(fs_unlink(image, "/") == -FS_EISDIR, "unlink / accepted");
    CHECK(fs_create(image, "/d/f/x") == -FS_ENOTDIR, "create below file accepted");
    CHECK(fs_open(image, "/d/f/x") == -FS_ENOTDIR, "open below file accepted");
    CHECK(fs_stat(image, "/d/f/x", &st) == -FS_ENOTDIR, "stat below file accepted");

    fd = fs_open(image, "/d/f");
    CHECK(fd >= 0, "open /d/f");
    CHECK(fs_close(image, fd) == 0, "close /d/f");

    CHECK(fs_mkdir(image, "/e") == 0, "mkdir /e");
    CHECK(fs_create(image, "/e/g") == 0, "create /e/g");
    CHECK(fs_rmdir(image, "/e") == -FS_ENOTEMPTY, "rmdir non-empty accepted");
    CHECK(fs_stat(image, "/e/g", &st) == 0, "child removed by failed rmdir");
    CHECK(fs_unlink(image, "/e/g") == 0, "unlink /e/g");
    CHECK(fs_rmdir(image, "/e") == 0, "rmdir /e");

    CHECK(fs_create(NULL, "/x") == -FS_EINVAL, "NULL image accepted by create");
    CHECK(fs_open(NULL, "/x") == -FS_EINVAL, "NULL image accepted by open");
    return 1;
}

static int test_unlink_while_open(void) {
    fs_info st;
    char buf[256];
    size_t got = 0;
    int h1, h2, h3;

    CHECK(fresh(), "format/mount failed");
    CHECK(fs_create(image, "/f") == 0, "create /f");
    h1 = fs_open(image, "/f");
    CHECK(h1 >= 0, "open h1");
    CHECK(fs_write(image, h1, "AAA", 3, 0) == 3, "write h1");
    h2 = fs_open(image, "/f");
    CHECK(h2 >= 0, "open h2");
    CHECK(h1 != h2, "two opens returned the same handle");

    CHECK(fs_unlink(image, "/f") == 0, "unlink open file");
    CHECK(fs_stat(image, "/f", &st) == -FS_ENOENT, "name survived unlink");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "unlink freed blocks while open");

    memset(buf, 0, sizeof buf);
    CHECK(fs_read(image, h1, buf, sizeof buf, 0) == 3, "read unlinked file");
    CHECK(memcmp(buf, "AAA", 3) == 0, "unlinked file content");

    CHECK(fs_write(image, h1, "ZZ", 2, 3) == 2, "extend unlinked file");
    memset(buf, 0, sizeof buf);
    CHECK(fs_read(image, h1, buf, sizeof buf, 0) == 5, "read extended unlinked file");
    CHECK(memcmp(buf, "AAAZZ", 5) == 0, "extended unlinked content");

    /* The same name now belongs to a different inode. */
    CHECK(fs_create(image, "/f") == 0, "recreate /f");
    h3 = fs_open(image, "/f");
    CHECK(h3 >= 0, "open recreated /f");
    memset(buf, 0x42, sizeof buf);
    CHECK(fs_write(image, h3, buf, 200, 0) == 200, "write recreated file");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 5, "block count after both files");

    memset(buf, 0, sizeof buf);
    CHECK(fs_read(image, h1, buf, sizeof buf, 0) == 5, "old handle size changed");
    CHECK(memcmp(buf, "AAAZZ", 5) == 0, "old handle aliased the new file");
    CHECK(fs_read(image, h1, buf, sizeof buf, 100) == 0, "old handle saw the new size");

    CHECK(fs_close(image, h1) == 0, "close h1");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 5, "blocks freed before last close");
    CHECK(fs_close(image, h2) == 0, "close h2");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 4, "last close did not free the inode");
    CHECK(fs_read(image, h2, buf, sizeof buf, 0) == -FS_EBADF, "closed handle still readable");
    CHECK(fs_close(image, h2) == -FS_EBADF, "double close accepted");

    CHECK(fs_unlink(image, "/f") == 0, "unlink recreated /f");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 4, "unlink with open handle freed blocks");
    CHECK(fs_close(image, h3) == 0, "close h3");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "last close of recreated file leaked");

    /* Without open handles unlink frees at once. */
    CHECK(mkfile("/g", "0123456789", 10) == 1, "fill /g");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "/g block count");
    CHECK(fs_unlink(image, "/g") == 0, "unlink /g");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "unlink without handles leaked");

    CHECK(read_all("/g", buf, sizeof buf, &got) == 0, "read_all on missing file succeeded");
    return 1;
}

static int test_handle_lifecycle(void) {
    int fds[FS_MAX_OPEN];
    char byte = 'x';

    CHECK(fresh(), "format/mount failed");
    CHECK(fs_create(image, "/f") == 0, "create /f");
    CHECK(fs_mkdir(image, "/d") == 0, "mkdir /d");

    for (int i = 0; i < FS_MAX_OPEN; i++) {
        fds[i] = fs_open(image, "/f");
        CHECK(fds[i] >= 0, "open within handle limit failed");
    }
    CHECK(fs_open(image, "/f") == -FS_EMFILE, "handle limit not enforced");

    CHECK(fs_close(image, fds[3]) == 0, "close one handle");
    CHECK(fs_read(image, fds[3], &byte, 1, 0) == -FS_EBADF, "closed handle readable");
    CHECK(fs_write(image, fds[3], &byte, 1, 0) == -FS_EBADF, "closed handle writable");
    CHECK(fs_truncate(image, fds[3], 1) == -FS_EBADF, "closed handle truncatable");
    CHECK(fs_close(image, fds[3]) == -FS_EBADF, "double close accepted");
    CHECK(fs_close(image, -1) == -FS_EBADF, "close(-1) accepted");
    CHECK(fs_close(image, 12345) == -FS_EBADF, "close(12345) accepted");
    {
        int extra = fs_open(image, "/f");
        CHECK(extra >= 0, "open after a close failed");
        CHECK(fs_open(image, "/d") == -FS_EISDIR, "open directory accepted");
        CHECK(fs_open(image, "/nope") == -FS_ENOENT, "open missing not ENOENT");
        CHECK(fs_mount(image, FS_IMAGE_SIZE) == -FS_EBUSY, "mount with open handles accepted");
        CHECK(fs_unmount(image) == -FS_EBUSY, "unmount with open handles accepted");

        for (int i = 0; i < FS_MAX_OPEN; i++) {
            if (i == 3) continue;
            CHECK(fs_close(image, fds[i]) == 0, "close remaining handle");
        }
        CHECK(fs_close(image, extra) == 0, "close the reopened handle");
    }
    CHECK(fs_unmount(image) == 0, "unmount without handles failed");
    CHECK(fs_mount(image, FS_IMAGE_SIZE) == 0, "remount failed");
    CHECK(fs_close(image, fds[0]) == -FS_EBADF, "old handle valid after remount");

    {
        int extra[FS_MAX_OPEN];
        int n = 0;
        for (int i = 0; i < FS_MAX_OPEN; i++) {
            extra[i] = fs_open(image, "/f");
            if (extra[i] < 0) break;
            n++;
        }
        CHECK(n == FS_MAX_OPEN, "handle table did not fill normally");
        CHECK(fs_unmount(image) == -FS_EBUSY, "unmount accepted a full handle table");
        for (int i = 0; i < n; i++)
            CHECK(fs_close(image, extra[i]) == 0, "close full-table handle");
        CHECK(fs_unmount(image) == 0, "unmount after closing all handles failed");
    }
    return 1;
}

static int test_data_semantics(void) {
    fs_info st;
    unsigned char buf[256];
    unsigned char big[FS_MAX_FILE_BYTES];
    int fd;

    CHECK(fresh(), "format/mount failed");
    CHECK(fs_create(image, "/f") == 0, "create /f");
    fd = fs_open(image, "/f");
    CHECK(fd >= 0, "open /f");

    CHECK(fs_write(image, fd, "ABCD", 4, 10) == 4, "write inside a hole");
    CHECK(fs_stat(image, "/f", &st) == 0 && st.size == 14, "size after hole write");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "hole write blocks");

    memset(buf, 0xAA, sizeof buf);
    CHECK(fs_read(image, fd, buf, 14, 0) == 14, "read hole range count");
    for (int i = 0; i < 10; i++) CHECK(buf[i] == 0, "hole is not zero");
    CHECK(memcmp(buf + 10, "ABCD", 4) == 0, "data after hole");

    memset(buf, 0xAA, sizeof buf);
    CHECK(fs_read(image, fd, buf, 100, 5) == 9, "partial read count at EOF");
    for (int i = 0; i < 5; i++) CHECK(buf[i] == 0, "partial read hole prefix");
    CHECK(memcmp(buf + 5, "ABCD", 4) == 0, "partial read data");
    CHECK(fs_read(image, fd, buf, 1, 14) == 0, "read at EOF not zero");
    CHECK(fs_read(image, fd, buf, 1, 100) == 0, "read past EOF not zero");

    CHECK(fs_write(image, fd, "X", 1, 100) == 1, "sparse write");
    CHECK(fs_stat(image, "/f", &st) == 0 && st.size == 101, "size after sparse write");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 2, "sparse write blocks");
    memset(buf, 0xAA, sizeof buf);
    CHECK(fs_read(image, fd, buf, 10, 95) == 6, "read sparse tail count");
    CHECK(buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0 && buf[4] == 0,
          "sparse gap not zero");
    CHECK(buf[5] == 'X', "sparse tail byte");

    CHECK(fs_truncate(image, fd, 32) == 0, "truncate to 32");
    CHECK(fs_stat(image, "/f", &st) == 0 && st.size == 32, "size after truncate down");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "truncate down blocks");
    CHECK(fs_truncate(image, fd, 64) == 0, "truncate to 64");
    memset(buf, 0xAA, sizeof buf);
    CHECK(fs_read(image, fd, buf, 64, 0) == 64, "read after grow count");
    for (int i = 32; i < 64; i++) CHECK(buf[i] == 0, "truncate extension not zero");
    CHECK(fs_truncate(image, fd, 0) == 0, "truncate to 0");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "truncate to 0 leaked blocks");

    memset(big, 0x5A, sizeof big);
    CHECK(fs_write(image, fd, big, FS_MAX_FILE_BYTES, 0) == FS_MAX_FILE_BYTES, "write max file");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - FS_MAX_FILE_BLOCKS, "max file blocks");
    CHECK(fs_write(image, fd, big, 8, FS_MAX_FILE_BYTES - 4) == -FS_EFBIG, "overwrite past max accepted");
    CHECK(fs_stat(image, "/f", &st) == 0 && st.size == FS_MAX_FILE_BYTES, "size changed on EFBIG");
    CHECK(fs_write(image, fd, big, 1, FS_MAX_FILE_BYTES) == -FS_EFBIG, "write at max accepted");
    CHECK(fs_write(image, fd, big, 0, FS_MAX_FILE_BYTES) == 0, "zero write at max rejected");
    CHECK(fs_write(image, fd, big, 0, FS_MAX_FILE_BYTES + 1) == 0, "zero write past max rejected");
    CHECK(fs_write(image, fd, big, 0, (size_t)-1) == 0, "zero write at a huge offset rejected");
    CHECK(fs_truncate(image, fd, FS_MAX_FILE_BYTES + 1) == -FS_EFBIG, "truncate past max accepted");
    CHECK(fs_stat(image, "/f", &st) == 0 && st.size == FS_MAX_FILE_BYTES, "size after failed truncate");

    CHECK(fs_write(image, fd, NULL, 4, 0) == -FS_EINVAL, "NULL write accepted");
    CHECK(fs_read(image, fd, NULL, 4, 0) == -FS_EINVAL, "NULL read accepted");
    CHECK(fs_write(image, fd, NULL, 0, 0) == 0, "zero-length NULL write rejected");
    CHECK(fs_read(image, fd, NULL, 0, 0) == 0, "zero-length NULL read rejected");
    CHECK(fs_write(image, fd, big, 1, (size_t)-1) == -FS_EFBIG, "huge offset write accepted");
    CHECK(fs_read(image, fd, buf, 1, (size_t)-1) == 0, "huge offset read");

    CHECK(fs_truncate(image, fd, 10) == 0, "truncate for refill");
    CHECK(fs_truncate(image, fd, 100) == 0, "truncate grow for refill");
    memset(buf, 0xAA, sizeof buf);
    CHECK(fs_read(image, fd, buf, 100, 0) == 100, "read refilled file");
    for (int i = 0; i < 10; i++) CHECK(buf[i] == 0x5A, "truncate lost surviving prefix");
    for (int i = 10; i < 100; i++) CHECK(buf[i] == 0, "truncate refill not zero");
    CHECK(fs_close(image, fd) == 0, "close /f");
    return 1;
}

static int test_accounting_and_atomicity(void) {
    fs_info st;
    unsigned char buf[2048];
    int fd;

    CHECK(fresh(), "format/mount failed");
    CHECK(fs_create(image, "/a") == 0, "create /a");
    fd = fs_open(image, "/a");
    CHECK(fd >= 0, "open /a");
    CHECK(fs_write(image, fd, buf, 64, 0) == 64, "write one block");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "one block accounted");
    CHECK(fs_truncate(image, fd, 0) == 0, "truncate to zero");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "truncate did not free the block");
    CHECK(fs_truncate(image, fd, 128) == 0, "truncate up to two blocks");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 2, "truncate up allocation");
    CHECK(fs_close(image, fd) == 0, "close /a");
    CHECK(fs_unlink(image, "/a") == 0, "unlink /a");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "unlink leaked blocks");

    /* Fill the disk. */
    CHECK(fs_create(image, "/big") == 0, "create /big");
    fd = fs_open(image, "/big");
    CHECK(fd >= 0, "open /big");
    CHECK(fs_write(image, fd, buf, 2048, 0) == 2048, "fill /big");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 32, "big block count");
    CHECK(fs_close(image, fd) == 0, "close /big");
    CHECK(fs_create(image, "/b") == 0, "create /b");
    fd = fs_open(image, "/b");
    CHECK(fd >= 0, "open /b");
    CHECK(fs_write(image, fd, buf, 2048, 0) == 2048, "fill /b");
    CHECK(fs_free_blocks(image) == 0, "disk not full");
    CHECK(fs_close(image, fd) == 0, "close /b");

    CHECK(fs_create(image, "/c") == 0, "create /c");
    fd = fs_open(image, "/c");
    CHECK(fd >= 0, "open /c");
    CHECK(fs_write(image, fd, buf, 1, 0) == -FS_ENOSPC, "write on a full disk accepted");
    CHECK(fs_stat(image, "/c", &st) == 0 && st.size == 0, "failed write changed the size");
    CHECK(fs_free_blocks(image) == 0, "failed write changed accounting");
    CHECK(fs_close(image, fd) == 0, "close /c");

    /* Free half of /big, then check all-or-nothing on a big write. */
    fd = fs_open(image, "/big");
    CHECK(fd >= 0, "reopen /big");
    CHECK(fs_truncate(image, fd, 1024) == 0, "truncate /big to half");
    CHECK(fs_free_blocks(image) == 16, "truncate did not free half");
    CHECK(fs_close(image, fd) == 0, "close /big");
    fd = fs_open(image, "/c");
    CHECK(fd >= 0, "reopen /c");
    CHECK(fs_write(image, fd, buf, 2000, 0) == -FS_ENOSPC, "over-capacity write accepted");
    CHECK(fs_stat(image, "/c", &st) == 0 && st.size == 0, "ENOSPC write changed the size");
    CHECK(fs_free_blocks(image) == 16, "ENOSPC write changed accounting");
    CHECK(fs_write(image, fd, buf, 1000, 0) == 1000, "write that exactly fits failed");
    CHECK(fs_free_blocks(image) == 0, "exact-fit write accounting");
    CHECK(fs_close(image, fd) == 0, "close /c");
    CHECK(fs_unlink(image, "/c") == 0, "unlink /c");
    CHECK(fs_free_blocks(image) == 16, "unlink /c did not free its blocks");
    CHECK(fs_unlink(image, "/big") == 0, "unlink /big");
    CHECK(fs_unlink(image, "/b") == 0, "unlink /b");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "final free count");

    /* Directory-entry limit. */
    CHECK(fresh(), "reformat failed");
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        char name[8];
        snprintf(name, sizeof name, "/f%d", i);
        CHECK(fs_create(image, name) == 0, "create within dirent limit failed");
    }
    CHECK(fs_create(image, "/overflow") == -FS_ENOSPC, "dirent limit not enforced");
    CHECK(fs_stat(image, "/overflow", &st) == -FS_ENOENT, "failed create left a name");
    CHECK(fs_create(image, "/f0") == -FS_EEXIST, "EEXIST did not win over ENOSPC");
    CHECK(fs_unlink(image, "/f0") == 0, "unlink for room");
    CHECK(fs_create(image, "/overflow") == 0, "create after freeing a dirent failed");

    /* Inode limit: root 1 + 5 dirs + 1 file + 6 + 3 = 16 inodes used. */
    CHECK(fresh(), "reformat failed");
    CHECK(fs_mkdir(image, "/d1") == 0, "mkdir d1");
    CHECK(fs_mkdir(image, "/d2") == 0, "mkdir d2");
    CHECK(fs_mkdir(image, "/d3") == 0, "mkdir d3");
    CHECK(fs_mkdir(image, "/d4") == 0, "mkdir d4");
    CHECK(fs_mkdir(image, "/d5") == 0, "mkdir d5");
    CHECK(fs_create(image, "/r1") == 0, "create root file");
    for (int i = 0; i < 6; i++) {
        char name[12];
        snprintf(name, sizeof name, "/d1/f%d", i);
        CHECK(fs_create(image, name) == 0, "fill d1");
    }
    CHECK(fs_create(image, "/d2/a") == 0, "create d2/a");
    CHECK(fs_create(image, "/d2/b") == 0, "create d2/b");
    CHECK(fs_create(image, "/d2/c") == 0, "create d2/c");
    CHECK(fs_create(image, "/d2/d") == -FS_ENOSPC, "inode limit not enforced");
    CHECK(fs_stat(image, "/d2/d", &st) == -FS_ENOENT, "failed inode create left a name");
    CHECK(fs_unlink(image, "/d1/f0") == 0, "free an inode");
    CHECK(fs_create(image, "/d2/d") == 0, "create after freeing an inode failed");

    /* A failed rmdir leaves the tree and accounting untouched. */
    CHECK(fresh(), "reformat failed");
    CHECK(fs_mkdir(image, "/keep") == 0, "mkdir keep");
    CHECK(fs_create(image, "/keep/x") == 0, "create keep/x");
    CHECK(fs_rmdir(image, "/keep") == -FS_ENOTEMPTY, "non-empty rmdir accepted");
    CHECK(fs_stat(image, "/keep/x", &st) == 0, "failed rmdir removed the child");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS, "failed rmdir changed accounting");
    return 1;
}

struct canary_box {
    unsigned char pre[32];
    unsigned char img[FS_IMAGE_SIZE] __attribute__((aligned(8)));
    unsigned char post[32];
};

static int canaries_ok(const struct canary_box *b) {
    for (int i = 0; i < 32; i++) {
        if (b->pre[i] != 0xA5 || b->post[i] != 0xA5) return 0;
    }
    return 1;
}

static int test_persistence_and_isolation(void) {
    static struct canary_box a, b;
    fs_info st;
    char buf[64];
    int fd;

    memset(&a, 0xA5, sizeof a);
    memset(&b, 0xA5, sizeof b);

    CHECK(fs_format(a.img, FS_IMAGE_SIZE) == 0, "format a");
    CHECK(fs_mount(a.img, FS_IMAGE_SIZE) == 0, "mount a");
    CHECK(fs_create(a.img, "/x") == 0, "create /x");
    fd = fs_open(a.img, "/x");
    CHECK(fd >= 0, "open /x");
    CHECK(fs_write(a.img, fd, "hello", 5, 0) == 5, "write /x");
    CHECK(fs_close(a.img, fd) == 0, "close /x");
    CHECK(fs_mkdir(a.img, "/d") == 0, "mkdir /d");
    CHECK(fs_create(a.img, "/d/y") == 0, "create /d/y");
    fd = fs_open(a.img, "/d/y");
    CHECK(fd >= 0, "open /d/y");
    CHECK(fs_write(a.img, fd, "xyz", 3, 0) == 3, "write /d/y");
    CHECK(fs_close(a.img, fd) == 0, "close /d/y");
    CHECK(canaries_ok(&a), "write outside the image (a)");

    CHECK(fs_unmount(a.img) == 0, "unmount a");
    memcpy(b.img, a.img, FS_IMAGE_SIZE);
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE) == 0, "mount image copy");
    CHECK(canaries_ok(&b), "write outside the image (b)");
    CHECK(fs_stat(b.img, "/x", &st) == 0 && st.type == FS_FILE && st.size == 5,
          "file lost across remount");
    fd = fs_open(b.img, "/x");
    CHECK(fd >= 0, "open /x on copy");
    memset(buf, 0, sizeof buf);
    CHECK(fs_read(b.img, fd, buf, sizeof buf, 0) == 5, "content lost across remount");
    CHECK(memcmp(buf, "hello", 5) == 0, "wrong content across remount");
    CHECK(fs_close(b.img, fd) == 0, "close /x on copy");
    CHECK(fs_stat(b.img, "/d/y", &st) == 0 && st.size == 3, "nested file lost across remount");
    CHECK(fs_free_blocks(b.img) == FS_MAX_BLOCKS - 2, "accounting lost across remount");

    /* Mount/unmount refuse open handles. */
    fd = fs_open(b.img, "/x");
    CHECK(fd >= 0, "open /x for busy test");
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE) == -FS_EBUSY, "mount with an open handle accepted");
    CHECK(fs_unmount(b.img) == -FS_EBUSY, "unmount with an open handle accepted");
    CHECK(fs_close(b.img, fd) == 0, "close /x for busy test");
    CHECK(fs_unmount(b.img) == 0, "unmount b");

    /* Bad arguments. */
    CHECK(fs_format(NULL, FS_IMAGE_SIZE) == -FS_EINVAL, "format(NULL) accepted");
    CHECK(fs_format(b.img, FS_IMAGE_SIZE - 1) == -FS_EINVAL, "short format accepted");
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE - 1) == -FS_EINVAL, "short mount accepted");
    memset(b.img, 0, FS_IMAGE_SIZE);
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE) == -FS_EINVAL, "mount of an unformatted image accepted");

    /* Two images must not share state. */
    CHECK(fs_format(a.img, FS_IMAGE_SIZE) == 0, "format a again");
    CHECK(fs_mount(a.img, FS_IMAGE_SIZE) == 0, "mount a again");
    CHECK(fs_create(a.img, "/onlyA") == 0, "create /onlyA");
    CHECK(fs_format(b.img, FS_IMAGE_SIZE) == 0, "format b again");
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE) == 0, "mount b again");
    CHECK(fs_create(b.img, "/onlyB") == 0, "create /onlyB");
    CHECK(fs_stat(a.img, "/onlyB", &st) == -FS_ENOENT, "image A sees image B's tree");
    CHECK(fs_stat(b.img, "/onlyA", &st) == -FS_ENOENT, "image B sees image A's tree");

    /* Handles are session state and do not survive a remount. */
    fd = fs_open(a.img, "/onlyA");
    CHECK(fd >= 0, "open /onlyA");
    CHECK(fs_close(a.img, fd) == 0, "close /onlyA");
    CHECK(fs_unmount(a.img) == 0, "unmount a");
    memcpy(b.img, a.img, FS_IMAGE_SIZE);
    CHECK(fs_mount(b.img, FS_IMAGE_SIZE) == 0, "mount a copy");
    CHECK(fs_read(b.img, fd, buf, 1, 0) == -FS_EBADF, "old handle valid on a copy");
    CHECK(canaries_ok(&a) && canaries_ok(&b), "write outside the image (final)");
    return 1;
}


static int test_rename_open_identity(void) {
    fs_info st;
    int fds, fdd, fd;
    char b[16];

    CHECK(fresh(), "fresh");
    CHECK(mkfile("/src", "SRC", 3) && mkfile("/dst", "DST", 3), "setup files");
    fds = fs_open(image, "/src");
    fdd = fs_open(image, "/dst");
    CHECK(fds >= 0 && fdd >= 0, "open both");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 2, "two blocks before rename");
    CHECK(fs_rename(image, "/src", "/dst") == 0, "rename over open target");
    CHECK(fs_stat(image, "/src", &st) == -FS_ENOENT, "old name gone");
    CHECK(fs_stat(image, "/dst", &st) == 0 && st.size == 3, "new name has source");
    memset(b, 0, sizeof b);
    CHECK(fs_read(image, fds, b, sizeof b, 0) == 3 && memcmp(b, "SRC", 3) == 0,
          "source handle still reads source");
    memset(b, 0, sizeof b);
    CHECK(fs_read(image, fdd, b, sizeof b, 0) == 3 && memcmp(b, "DST", 3) == 0,
          "target handle still reads old target");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 2, "open target block retained");
    CHECK(fs_close(image, fdd) == 0, "close target handle");
    CHECK(fs_free_blocks(image) == FS_MAX_BLOCKS - 1, "last target close frees its block");
    CHECK(fs_close(image, fds) == 0, "close source handle");
    fd = fs_open(image, "/dst");
    CHECK(fd >= 0, "reopen new name");
    memset(b, 0, sizeof b);
    CHECK(fs_read(image, fd, b, sizeof b, 0) == 3 && memcmp(b, "SRC", 3) == 0,
          "new name points at source inode");
    CHECK(fs_close(image, fd) == 0, "close reopened");
    return 1;
}

static int test_rename_directories(void) {
    fs_info st;
    char b[8];

    CHECK(fresh(), "fresh");
    CHECK(fs_mkdir(image, "/a") == 0 && fs_mkdir(image, "/a/b") == 0, "dirs");
    CHECK(mkfile("/a/b/f", "F", 1), "file in subtree");
    CHECK(fs_rename(image, "/a", "/a/b/c") == -FS_EINVAL, "dir into own subtree accepted");
    CHECK(fs_stat(image, "/a/b/f", &st) == 0 && st.size == 1, "subtree changed on EINVAL");
    CHECK(fs_rename(image, "/a/b", "/a") == -FS_ENOTEMPTY, "non-empty target dir replaced");
    CHECK(fs_mkdir(image, "/empty") == 0, "empty dir");
    CHECK(fs_rename(image, "/a/b", "/empty") == 0, "dir over empty dir");
    CHECK(fs_stat(image, "/a/b", &st) == -FS_ENOENT, "source dir name gone");
    memset(b, 0, sizeof b);
    CHECK(read_all("/empty/f", b, sizeof b, &(size_t){0}), "subtree moved with dir");
    CHECK(memcmp(b, "F", 1) == 0, "moved subtree content");
    CHECK(fs_rename(image, "/empty", "/empty/x") == -FS_EINVAL, "moved dir into itself");
    CHECK(fs_create(image, "/file") == 0, "file");
    CHECK(fs_rename(image, "/file", "/a") == -FS_EISDIR, "file over dir accepted");
    CHECK(fs_stat(image, "/file", &st) == 0, "file lost on EISDIR");
    CHECK(fs_rename(image, "/a", "/file") == -FS_ENOTDIR, "dir over file accepted");
    CHECK(fs_rename(image, "/file", "/file") == 0, "same path");
    CHECK(fs_rename(image, "/", "/x") == -FS_EINVAL, "root source accepted");
    CHECK(fs_rename(image, "/file", "/") == -FS_EINVAL, "root target accepted");
    CHECK(fs_rename(image, "/missing", "/x") == -FS_ENOENT, "missing source");
    CHECK(fs_rename(image, "/file", "/no/dir") == -FS_ENOENT, "missing target parent");
    return 1;
}

static int test_rename_atomicity_capacity(void) {
    fs_info st;
    char b[8];

    CHECK(fresh(), "fresh");
    CHECK(fs_mkdir(image, "/full") == 0, "full dir");
    for (int i = 1; i <= FS_MAX_DIRENTS; i++) {
        char p[32];
        snprintf(p, sizeof p, "/full/f%d", i);
        CHECK(fs_create(image, p) == 0, "fill dir");
    }
    CHECK(mkfile("/src", "S", 1), "source");
    CHECK(fs_rename(image, "/src", "/full/new") == -FS_ENOSPC, "full target parent accepted");
    CHECK(fs_stat(image, "/src", &st) == 0 && st.size == 1, "source lost on ENOSPC");
    CHECK(fs_stat(image, "/full/new", &st) == -FS_ENOENT, "target created on ENOSPC");
    CHECK(fs_rename(image, "/src", "/full/f1") == 0, "replace in full dir");
    CHECK(fs_stat(image, "/src", &st) == -FS_ENOENT, "source gone after replace");
    CHECK(fs_stat(image, "/full/f1", &st) == 0 && st.size == 1, "target has source");
    CHECK(fs_rename(image, "/full/f1", "/full/f7") == 0, "same-dir rename in full dir");
    CHECK(fs_stat(image, "/full/f7", &st) == 0 && st.size == 1, "same-dir rename target");
    CHECK(mkfile("/src2", "T", 1), "source2");
    CHECK(fs_mkdir(image, "/tdir") == 0, "type target");
    CHECK(fs_rename(image, "/src2", "/tdir") == -FS_EISDIR, "type error");
    CHECK(fs_stat(image, "/src2", &st) == 0 && st.size == 1, "source lost on type error");
    CHECK(fs_mkdir(image, "/nd") == 0, "non-empty target");
    CHECK(mkfile("/nd/x", "X", 1), "target child");
    CHECK(fs_mkdir(image, "/src3") == 0 && fs_mkdir(image, "/src3/y") == 0, "source3 dir");
    CHECK(fs_rename(image, "/src3", "/nd") == -FS_ENOTEMPTY, "non-empty target");
    CHECK(fs_stat(image, "/src3/y", &st) == 0, "source lost on ENOTEMPTY");
    (void)b;
    return 1;
}

int main(void) {
    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"basic_namespace", test_basic_namespace},
        {"path_and_error_codes", test_path_and_error_codes},
        {"unlink_while_open", test_unlink_while_open},
        {"handle_lifecycle", test_handle_lifecycle},
        {"data_semantics", test_data_semantics},
        {"accounting_and_atomicity", test_accounting_and_atomicity},
        {"persistence_and_isolation", test_persistence_and_isolation},
        {"rename_open_identity", test_rename_open_identity},
        {"rename_directories", test_rename_directories},
        {"rename_atomicity_capacity", test_rename_atomicity_capacity},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        why[0] = '\0';
        if (tests[i].fn()) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown");
            failed++;
        }
    }
    if (failed) {
        printf("%d HIDDEN TEST(S) FAILED\n", failed);
        return 1;
    }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
