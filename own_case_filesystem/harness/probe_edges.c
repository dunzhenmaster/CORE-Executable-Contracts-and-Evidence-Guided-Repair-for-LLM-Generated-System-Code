#include <stdio.h>
#include <string.h>

#include "../task/fs.h"

static unsigned char image[FS_IMAGE_SIZE] __attribute__((aligned(8)));
static int failures;
static int checks;

static void check(const char *name, int cond) {
    checks++;
    if (!cond) {
        printf("FAIL %s\n", name);
        failures++;
    }
}

static int fresh(void) {
    memset(image, 0, FS_IMAGE_SIZE);
    if (fs_format(image, FS_IMAGE_SIZE) != 0) return 0;
    if (fs_mount(image, FS_IMAGE_SIZE) != 0) return 0;
    return 1;
}

static int mkfile(const char *path, const void *data, size_t len) {
    int fd;
    if (fs_create(image, path) != 0) return 0;
    fd = fs_open(image, path);
    if (fd < 0) return 0;
    if (fs_write(image, fd, data, len, 0) != (long)len) return 0;
    return fs_close(image, fd) == 0;
}

static fs_info info(const char *path) {
    fs_info st = {-1, (size_t)-1};
    if (fs_stat(image, path, &st) != 0) {
        st.type = -2;
        st.size = (size_t)-2;
    }
    return st;
}

int main(void) {
    unsigned char buf[256];
    unsigned char big[FS_MAX_FILE_BYTES];
    int fd, h[FS_MAX_OPEN];
    fs_info st;
    char longname[19];

    /* initialization */
    check("image_size", fs_image_size() == FS_IMAGE_SIZE);
    check("format_null", fs_format(NULL, FS_IMAGE_SIZE) == -FS_EINVAL);
    check("format_short", fs_format(image, FS_IMAGE_SIZE - 1) == -FS_EINVAL);
    memset(image, 0, sizeof image);
    check("mount_unformatted", fs_mount(image, FS_IMAGE_SIZE) == -FS_EINVAL);
    check("mount_null", fs_mount(NULL, FS_IMAGE_SIZE) == -FS_EINVAL);
    check("format_ok", fresh());
    check("fresh_free", fs_free_blocks(image) == FS_MAX_BLOCKS);
    st = info("/");
    check("root_type", st.type == FS_DIR);
    check("root_size", st.size == 0);
    check("stat_null_st", fs_stat(image, "/", NULL) == -FS_EINVAL);
    check("stat_null_image", fs_stat(NULL, "/", &st) == -FS_EINVAL);

    /* path grammar */
    check("path_null", fs_stat(image, NULL, &st) == -FS_EINVAL);
    check("path_empty", fs_stat(image, "", &st) == -FS_EINVAL);
    check("path_relative", fs_stat(image, "a", &st) == -FS_EINVAL);
    check("path_trailing", fs_stat(image, "/a/", &st) == -FS_EINVAL);
    check("path_double_slash", fs_stat(image, "//a", &st) == -FS_EINVAL);
    check("path_empty_comp", fs_stat(image, "/a//b", &st) == -FS_EINVAL);
    check("path_dot", fs_stat(image, "/a.b", &st) == -FS_EINVAL);
    check("path_space", fs_stat(image, "/a b", &st) == -FS_EINVAL);
    check("path_depth", fs_stat(image, "/a/b/c/d", &st) == -FS_EINVAL);
    memset(longname, 'a', sizeof longname);
    longname[0] = '/';
    longname[17] = '\0';
    check("name_16", fs_stat(image, longname, &st) == -FS_EINVAL);
    longname[16] = '\0';
    check("name_15", fs_mkdir(image, longname) == 0);

    /* namespace and error mapping */
    check("mkdir_d", fs_mkdir(image, "/d") == 0);
    check("create_f", fs_create(image, "/d/f") == 0);
    check("open_dir", fs_open(image, "/d") == -FS_EISDIR);
    check("create_dir_exist", fs_create(image, "/d") == -FS_EEXIST);
    check("mkdir_dir_exist", fs_mkdir(image, "/d") == -FS_EEXIST);
    check("mkdir_root", fs_mkdir(image, "/") == -FS_EEXIST);
    check("create_root", fs_create(image, "/") == -FS_EEXIST);
    check("unlink_dir", fs_unlink(image, "/d") == -FS_EISDIR);
    check("unlink_root", fs_unlink(image, "/") == -FS_EISDIR);
    check("rmdir_file", fs_rmdir(image, "/d/f") == -FS_ENOTDIR);
    check("rmdir_root", fs_rmdir(image, "/") < 0);
    check("create_below_file", fs_create(image, "/d/f/x") == -FS_ENOTDIR);
    check("open_below_file", fs_open(image, "/d/f/x") == -FS_ENOTDIR);
    check("stat_missing", fs_stat(image, "/nope", &st) == -FS_ENOENT);
    check("unlink_missing", fs_unlink(image, "/nope") == -FS_ENOENT);
    check("rmdir_missing", fs_rmdir(image, "/nope") == -FS_ENOENT);
    check("open_missing", fs_open(image, "/nope") == -FS_ENOENT);
    check("mkdir_e", fs_mkdir(image, "/e") == 0);
    check("create_g", fs_create(image, "/e/g") == 0);
    check("rmdir_nonempty", fs_rmdir(image, "/e") == -FS_ENOTEMPTY);
    check("rmdir_kept_child", info("/e/g").type == FS_FILE);
    check("unlink_g", fs_unlink(image, "/e/g") == 0);
    check("rmdir_e", fs_rmdir(image, "/e") == 0);
    check("stat_d_f", info("/d/f").type == FS_FILE);

    /* handles */
    fd = fs_open(image, "/d/f");
    check("open_file", fd >= 0);
    check("close_file", fs_close(image, fd) == 0);
    check("double_close", fs_close(image, fd) == -FS_EBADF);
    check("read_closed", fs_read(image, fd, buf, 1, 0) == -FS_EBADF);
    check("write_closed", fs_write(image, fd, buf, 1, 0) == -FS_EBADF);
    check("truncate_closed", fs_truncate(image, fd, 1) == -FS_EBADF);
    check("close_neg", fs_close(image, -1) == -FS_EBADF);
    check("close_forged", fs_close(image, 12345) == -FS_EBADF);

    for (int i = 0; i < FS_MAX_OPEN; i++) h[i] = fs_open(image, "/d/f");
    check("open_8", h[0] >= 0 && h[7] >= 0);
    check("emfile", fs_open(image, "/d/f") == -FS_EMFILE);
    check("mount_busy", fs_mount(image, FS_IMAGE_SIZE) == -FS_EBUSY);
    check("unmount_busy", fs_unmount(image) == -FS_EBUSY);
    for (int i = 0; i < FS_MAX_OPEN; i++) fs_close(image, h[i]);
    check("unmount_ok", fs_unmount(image) == 0);
    check("mount_again", fs_mount(image, FS_IMAGE_SIZE) == 0);
    check("old_fd_after_remount", fs_close(image, fd) == -FS_EBADF);

    /* unlink while open: the name goes, the inode stays until the last close */
    check("fresh_u", fresh());
    check("create_u", fs_create(image, "/u") == 0);
    h[0] = fs_open(image, "/u");
    check("open_u1", h[0] >= 0);
    check("write_u", fs_write(image, h[0], "AAA", 3, 0) == 3);
    h[1] = fs_open(image, "/u");
    check("open_u2", h[1] >= 0);
    check("unlink_u", fs_unlink(image, "/u") == 0);
    check("u_gone", fs_stat(image, "/u", &st) == -FS_ENOENT);
    check("u_free_kept", fs_free_blocks(image) == FS_MAX_BLOCKS - 1);
    memset(buf, 0, sizeof buf);
    check("u_read", fs_read(image, h[0], buf, sizeof buf, 0) == 3 &&
                        memcmp(buf, "AAA", 3) == 0);
    check("u_create_again", fs_create(image, "/u") == 0);
    h[2] = fs_open(image, "/u");
    check("u_open3", h[2] >= 0);
    memset(buf, 0x42, sizeof buf);
    check("u_write_new", fs_write(image, h[2], buf, 200, 0) == 200);
    memset(buf, 0, sizeof buf);
    check("u_isolated", fs_read(image, h[0], buf, sizeof buf, 0) == 3 &&
                            memcmp(buf, "AAA", 3) == 0);
    check("u_free_both", fs_free_blocks(image) == FS_MAX_BLOCKS - 5);
    check("u_close1", fs_close(image, h[0]) == 0);
    check("u_free_mid", fs_free_blocks(image) == FS_MAX_BLOCKS - 5);
    check("u_close2", fs_close(image, h[1]) == 0);
    check("u_free_old", fs_free_blocks(image) == FS_MAX_BLOCKS - 4);
    check("u_close3", fs_close(image, h[2]) == 0);
    check("u_unlink", fs_unlink(image, "/u") == 0);
    check("u_final_free", fs_free_blocks(image) == FS_MAX_BLOCKS);

    /* data semantics */
    check("fresh2", fresh());
    check("create_data", fs_create(image, "/f") == 0);
    fd = fs_open(image, "/f");
    check("open_data", fd >= 0);
    check("hole_write", fs_write(image, fd, "ABCD", 4, 10) == 4);
    check("hole_size", info("/f").size == 14);
    check("hole_blocks", fs_free_blocks(image) == FS_MAX_BLOCKS - 1);
    memset(buf, 0xAA, sizeof buf);
    check("hole_read", fs_read(image, fd, buf, 14, 0) == 14);
    check("hole_zero_0", buf[0] == 0 && buf[9] == 0);
    check("hole_data", memcmp(buf + 10, "ABCD", 4) == 0);
    check("partial_read", fs_read(image, fd, buf, 100, 5) == 9);
    check("eof_read", fs_read(image, fd, buf, 1, 14) == 0);
    check("past_eof_read", fs_read(image, fd, buf, 1, 100) == 0);
    check("sparse_write", fs_write(image, fd, "X", 1, 100) == 1);
    check("sparse_size", info("/f").size == 101);
    check("sparse_blocks", fs_free_blocks(image) == FS_MAX_BLOCKS - 2);
    check("truncate_down", fs_truncate(image, fd, 32) == 0);
    check("truncate_down_size", info("/f").size == 32);
    check("truncate_down_blocks", fs_free_blocks(image) == FS_MAX_BLOCKS - 1);
    check("truncate_up", fs_truncate(image, fd, 64) == 0);
    memset(buf, 0xAA, sizeof buf);
    fs_read(image, fd, buf, 64, 0);
    check("truncate_up_zero", buf[32] == 0 && buf[63] == 0);
    check("truncate_zero", fs_truncate(image, fd, 0) == 0);
    check("truncate_zero_free", fs_free_blocks(image) == FS_MAX_BLOCKS);

    memset(big, 0x5A, sizeof big);
    check("write_max", fs_write(image, fd, big, FS_MAX_FILE_BYTES, 0) == FS_MAX_FILE_BYTES);
    check("max_blocks", fs_free_blocks(image) == FS_MAX_BLOCKS - FS_MAX_FILE_BLOCKS);
    check("write_past_max", fs_write(image, fd, big, 8, FS_MAX_FILE_BYTES - 4) == -FS_EFBIG);
    check("size_after_efbig", info("/f").size == FS_MAX_FILE_BYTES);
    check("zero_write_at_max", fs_write(image, fd, big, 0, FS_MAX_FILE_BYTES) == 0);
    check("zero_write_past_max", fs_write(image, fd, big, 0, FS_MAX_FILE_BYTES + 1) == 0);
    check("zero_write_huge_off", fs_write(image, fd, big, 0, (size_t)-1) == 0);
    check("truncate_past_max", fs_truncate(image, fd, FS_MAX_FILE_BYTES + 1) == -FS_EFBIG);
    check("null_write", fs_write(image, fd, NULL, 1, 0) == -FS_EINVAL);
    check("null_read", fs_read(image, fd, NULL, 1, 0) == -FS_EINVAL);
    check("null_zero_write", fs_write(image, fd, NULL, 0, 0) == 0);
    check("null_zero_read", fs_read(image, fd, NULL, 0, 0) == 0);
    check("huge_write_off", fs_write(image, fd, big, 1, (size_t)-1) == -FS_EFBIG);
    check("huge_read_off", fs_read(image, fd, buf, 1, (size_t)-1) == 0);
    check("truncate_10", fs_truncate(image, fd, 10) == 0);
    check("truncate_100", fs_truncate(image, fd, 100) == 0);
    memset(buf, 0xAA, sizeof buf);
    fs_read(image, fd, buf, 100, 0);
    check("truncate_prefix", buf[0] == 0x5A && buf[9] == 0x5A);
    check("truncate_refill_zero", buf[10] == 0 && buf[99] == 0);
    fs_close(image, fd);

    /* accounting and atomicity */
    check("fresh3", fresh());
    check("create_a", fs_create(image, "/a") == 0);
    fd = fs_open(image, "/a");
    check("write_one_block", fs_write(image, fd, big, 64, 0) == 64);
    check("one_block", fs_free_blocks(image) == FS_MAX_BLOCKS - 1);
    check("truncate_a0", fs_truncate(image, fd, 0) == 0);
    check("truncate_a0_free", fs_free_blocks(image) == FS_MAX_BLOCKS);
    check("truncate_a128", fs_truncate(image, fd, 128) == 0);
    check("truncate_a128_free", fs_free_blocks(image) == FS_MAX_BLOCKS - 2);
    fs_close(image, fd);
    check("unlink_a", fs_unlink(image, "/a") == 0);
    check("unlink_a_free", fs_free_blocks(image) == FS_MAX_BLOCKS);

    check("fresh4", fresh());
    check("fill_big", mkfile("/big", big, 2048));
    check("fill_b", mkfile("/b", big, 2048));
    check("disk_full", fs_free_blocks(image) == 0);
    check("create_c", fs_create(image, "/c") == 0);
    fd = fs_open(image, "/c");
    check("enospc_write", fs_write(image, fd, big, 1, 0) == -FS_ENOSPC);
    check("enospc_size", info("/c").size == 0);
    check("enospc_free", fs_free_blocks(image) == 0);
    fs_close(image, fd);
    fd = fs_open(image, "/big");
    check("truncate_big", fs_truncate(image, fd, 1024) == 0);
    check("half_free", fs_free_blocks(image) == 16);
    fs_close(image, fd);
    fd = fs_open(image, "/c");
    check("enospc_atomic", fs_write(image, fd, big, 2000, 0) == -FS_ENOSPC);
    check("enospc_atomic_size", info("/c").size == 0);
    check("enospc_atomic_free", fs_free_blocks(image) == 16);
    check("exact_fit", fs_write(image, fd, big, 1000, 0) == 1000);
    check("exact_fit_free", fs_free_blocks(image) == 0);
    fs_close(image, fd);

    check("fresh5", fresh());
    for (int i = 0; i < FS_MAX_DIRENTS; i++) {
        char name[8];
        snprintf(name, sizeof name, "/f%d", i);
        check("dirent_mk", fs_create(image, name) == 0);
    }
    check("dirent_limit", fs_create(image, "/over") == -FS_ENOSPC);
    check("dirent_limit_stat", fs_stat(image, "/over", &st) == -FS_ENOENT);
    check("eexist_first", fs_create(image, "/f0") == -FS_EEXIST);
    check("dirent_free", fs_unlink(image, "/f0") == 0);
    check("dirent_after_free", fs_create(image, "/over") == 0);

    /* inode limit: 16 inodes including the root */
    check("fresh6", fresh());
    check("i_d1", fs_mkdir(image, "/d1") == 0);
    check("i_d2", fs_mkdir(image, "/d2") == 0);
    check("i_d3", fs_mkdir(image, "/d3") == 0);
    check("i_d4", fs_mkdir(image, "/d4") == 0);
    check("i_d5", fs_mkdir(image, "/d5") == 0);
    check("i_r1", fs_create(image, "/r1") == 0);
    for (int i = 0; i < 6; i++) {
        char name[12];
        snprintf(name, sizeof name, "/d1/f%d", i);
        check("i_d1f", fs_create(image, name) == 0);
    }
    check("i_a", fs_create(image, "/d2/a") == 0);
    check("i_b", fs_create(image, "/d2/b") == 0);
    check("i_c", fs_create(image, "/d2/c") == 0);
    check("inode_limit", fs_create(image, "/d2/d") == -FS_ENOSPC);
    check("inode_no_name", fs_stat(image, "/d2/d", &st) == -FS_ENOENT);
    check("inode_free", fs_unlink(image, "/d1/f0") == 0);
    check("inode_reuse", fs_create(image, "/d2/d") == 0);

    /* persistence and isolation */
    {
        static struct {
            unsigned char pre[32];
            unsigned char img[FS_IMAGE_SIZE] __attribute__((aligned(8)));
            unsigned char post[32];
        } a, b, c;
        memset(&a, 0xA5, sizeof a);
        memset(&b, 0xA5, sizeof b);
        memset(&c, 0xA5, sizeof c);
        check("p_format", fs_format(a.img, FS_IMAGE_SIZE) == 0);
        check("p_mount", fs_mount(a.img, FS_IMAGE_SIZE) == 0);
        check("p_create", fs_create(a.img, "/x") == 0);
        fd = fs_open(a.img, "/x");
        check("p_write", fs_write(a.img, fd, "hello", 5, 0) == 5);
        fs_close(a.img, fd);
        check("p_unmount", fs_unmount(a.img) == 0);
        memcpy(b.img, a.img, FS_IMAGE_SIZE);
        check("p_remount", fs_mount(b.img, FS_IMAGE_SIZE) == 0);
        fd = fs_open(b.img, "/x");
        check("p_open", fd >= 0);
        memset(buf, 0, sizeof buf);
        check("p_read", fs_read(b.img, fd, buf, sizeof buf, 0) == 5 && memcmp(buf, "hello", 5) == 0);
        fs_close(b.img, fd);
        check("p_free", fs_free_blocks(b.img) == FS_MAX_BLOCKS - 1);
        check("p_canary_a", a.pre[0] == 0xA5 && a.post[0] == 0xA5);
        check("p_canary_b", b.pre[0] == 0xA5 && b.post[0] == 0xA5);
        /* isolation */
        check("iso_format_a", fs_format(a.img, FS_IMAGE_SIZE) == 0 && fs_mount(a.img, FS_IMAGE_SIZE) == 0);
        check("iso_create_a", fs_create(a.img, "/onlyA") == 0);
        check("iso_format_b", fs_format(b.img, FS_IMAGE_SIZE) == 0 && fs_mount(b.img, FS_IMAGE_SIZE) == 0);
        check("iso_create_b", fs_create(b.img, "/onlyB") == 0);
        check("iso_a", fs_stat(a.img, "/onlyB", &st) == -FS_ENOENT);
        check("iso_b", fs_stat(b.img, "/onlyA", &st) == -FS_ENOENT);
        /* old handle does not survive a copy */
        fd = fs_open(a.img, "/onlyA");
        check("iso_open", fd >= 0);
        fs_close(a.img, fd);
        fs_unmount(a.img);
        memcpy(c.img, a.img, FS_IMAGE_SIZE);
        check("iso_remount", fs_mount(c.img, FS_IMAGE_SIZE) == 0);
        check("iso_old_fd", fs_read(c.img, fd, buf, 1, 0) == -FS_EBADF);
    }


    /* rename */
    {
        int fds, fdd;
        check("rn_fresh", fresh());
        check("rn_files", mkfile("/src", "SRC", 3) && mkfile("/dst", "DST", 3));
        fds = fs_open(image, "/src"); fdd = fs_open(image, "/dst");
        check("rn_opens", fds >= 0 && fdd >= 0);
        check("rn_rc", fs_rename(image, "/src", "/dst") == 0);
        check("rn_old_gone", fs_stat(image, "/src", &st) == -FS_ENOENT);
        check("rn_new", fs_stat(image, "/dst", &st) == 0 && st.size == 3);
        memset(buf, 0, sizeof buf);
        check("rn_src_handle", fs_read(image, fds, buf, sizeof buf, 0) == 3 && memcmp(buf, "SRC", 3) == 0);
        memset(buf, 0, sizeof buf);
        check("rn_dst_handle", fs_read(image, fdd, buf, sizeof buf, 0) == 3 && memcmp(buf, "DST", 3) == 0);
        check("rn_blocks_held", fs_free_blocks(image) == FS_MAX_BLOCKS - 2);
        fs_close(image, fdd);
        check("rn_target_close_frees", fs_free_blocks(image) == FS_MAX_BLOCKS - 1);
        fs_close(image, fds);
        check("rn_same", fs_rename(image, "/dst", "/dst") == 0);
        check("rn_root", fs_rename(image, "/", "/x") == -FS_EINVAL);
        check("rn_missing", fs_rename(image, "/nope", "/x") == -FS_ENOENT);
        check("rn_parent", fs_rename(image, "/dst", "/no/x") == -FS_ENOENT);
        check("rn_mkdirs", fs_mkdir(image, "/a") == 0 && fs_mkdir(image, "/a/b") == 0);
        check("rn_subtree", fs_rename(image, "/a", "/a/b/c") == -FS_EINVAL);
        check("rn_subtree_kept", fs_stat(image, "/a/b", &st) == 0);
        check("rn_nonempty", fs_rename(image, "/a/b", "/a") == -FS_ENOTEMPTY);
        check("rn_empty_target", fs_mkdir(image, "/e") == 0 && fs_rename(image, "/a/b", "/e") == 0);
        check("rn_moved", fs_stat(image, "/e", &st) == 0 && fs_stat(image, "/a/b", &st) == -FS_ENOENT);
        check("rn_type_file_dir", fs_create(image, "/f") == 0 && fs_rename(image, "/f", "/a") == -FS_EISDIR);
        check("rn_type_dir_file", fs_rename(image, "/e", "/f") == -FS_ENOTDIR);
        check("rn_full_dir", fs_mkdir(image, "/full") == 0);
        for (int i = 0; i < FS_MAX_DIRENTS; i++) {
            char pth[32]; snprintf(pth, sizeof pth, "/full/f%d", i);
            if (fs_create(image, pth) != 0) { check("rn_fill", 0); break; }
        }
        check("rn_enospc", fs_rename(image, "/dst", "/full/new") == -FS_ENOSPC);
        check("rn_enospc_kept", fs_stat(image, "/dst", &st) == 0);
        check("rn_replace_full", fs_rename(image, "/dst", "/full/f0") == 0);
    }

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
