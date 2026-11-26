#include <stdio.h>
#include <string.h>

#include "fs.h"

static unsigned char image[FS_IMAGE_SIZE] __attribute__((aligned(8)));
static char buf[64];

static int check(int cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        return 0;
    }
    return 1;
}

int main(void) {
    fs_info st;
    int fd;

    if (!check(fs_image_size() == FS_IMAGE_SIZE, "fs_image_size")) return 1;
    if (!check(fs_format(image, sizeof image) == 0, "format")) return 1;
    if (!check(fs_mount(image, sizeof image) == 0, "mount")) return 1;
    if (!check(fs_free_blocks(image) == FS_MAX_BLOCKS, "fresh free blocks")) return 1;

    if (!check(fs_mkdir(image, "/dir") == 0, "mkdir")) return 1;
    if (!check(fs_create(image, "/dir/hello") == 0, "create")) return 1;

    fd = fs_open(image, "/dir/hello");
    if (!check(fd >= 0, "open")) return 1;
    if (!check(fs_write(image, fd, "hello", 5, 0) == 5, "write")) return 1;

    if (!check(fs_stat(image, "/dir/hello", &st) == 0, "stat")) return 1;
    if (!check(st.type == FS_FILE && st.size == 5, "stat fields")) return 1;

    memset(buf, 0, sizeof buf);
    if (!check(fs_read(image, fd, buf, sizeof buf, 0) == 5, "read count")) return 1;
    if (!check(memcmp(buf, "hello", 5) == 0, "read content")) return 1;

    if (!check(fs_close(image, fd) == 0, "close")) return 1;
    if (!check(fs_unlink(image, "/dir/hello") == 0, "unlink")) return 1;
    if (!check(fs_stat(image, "/dir/hello", &st) == -FS_ENOENT, "gone after unlink")) return 1;
    if (!check(fs_rmdir(image, "/dir") == 0, "rmdir")) return 1;
    if (!check(fs_create(image, "/src") == 0, "create src")) return 1;
    fd = fs_open(image, "/src");
    if (!check(fd >= 0, "open src")) return 1;
    if (!check(fs_write(image, fd, "X", 1, 0) == 1, "write src")) return 1;
    if (!check(fs_close(image, fd) == 0, "close src")) return 1;
    if (!check(fs_rename(image, "/src", "/dst") == 0, "rename")) return 1;
    if (!check(fs_stat(image, "/src", &st) == -FS_ENOENT, "old name gone")) return 1;
    if (!check(fs_stat(image, "/dst", &st) == 0 && st.size == 1, "new name exists")) return 1;
    if (!check(fs_unlink(image, "/dst") == 0, "unlink dst")) return 1;

    if (!check(fs_unmount(image) == 0, "unmount")) return 1;
    if (!check(fs_free_blocks(image) == FS_MAX_BLOCKS, "free blocks restored")) return 1;

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
