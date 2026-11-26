#ifndef FS_H
#define FS_H

#include <stddef.h>

/*
 * Tiny in-memory file system (deterministic, no I/O).
 *
 * Model
 * -----
 * All file-system state lives in a caller-provided image of FS_IMAGE_SIZE bytes.
 * fs_format() creates an empty file system whose root directory is "/";
 * fs_mount() makes an image usable. Every other call takes the image pointer.
 *
 * A path is absolute: "/", "/name" or "/dir/sub/name". At most FS_MAX_DEPTH
 * components are allowed, counting the root. A component is 1..FS_MAX_NAME
 * characters from [A-Za-z0-9_-]; there is no ".", "..", and no trailing slash.
 * Names are unique within a directory, and a directory holds at most
 * FS_MAX_DIRENTS entries.
 *
 * A file is a byte sequence of size 0..FS_MAX_FILE_BYTES. Storage is allocated in
 * FS_BLOCK_SIZE blocks for every block the size covers. Bytes that were never
 * written (holes, or the part beyond the old end after a write or truncate) read
 * as zero. Directories occupy an inode but no data blocks, and report size 0.
 *
 * Open handles
 * ------------
 * fs_open() returns a non-negative handle for a file. A handle stays valid until
 * fs_close() even if the file's name is unlinked: unlink removes the name at once,
 * but the inode and its blocks stay alive while any handle on it is open and are
 * released by the last close. Handles are session state: no handle may be open
 * when fs_mount() or fs_unmount() is called. A closed handle is invalid, and its
 * value must not be used again.
 *
 * Rules
 * -----
 * - Failed calls leave the logical state unchanged: namespace, sizes, contents,
 *   block accounting and the handle table. Validate before writing.
 * - fs_read returns the number of bytes transferred (0 at end of file, fewer than
 *   requested when the range crosses the end); a range past the end is not an
 *   error. fs_write transfers all len bytes or fails; the range may extend the
 *   file and the gap is zero-filled.
 * - fs_truncate shrinks or extends the file; extension is zero-filled, and
 *   shrinking frees whole blocks that the new size no longer covers.
 * - fs_free_blocks reports free data blocks. Data blocks are allocated only for
 *   file bytes, never for directories or metadata.
 * - Error codes (returned negated): -FS_ENOENT (a path component does not exist),
 *   -FS_EEXIST (the final name already exists), -FS_ENOTDIR (a non-final component
 *   is a file), -FS_EISDIR (a file operation on a directory), -FS_ENOTEMPTY (rmdir
 *   on a non-empty directory), -FS_ENOSPC (an inode, directory-entry or block
 *   limit is reached), -FS_EBADF (invalid or closed handle), -FS_EFBIG (a file
 *   would exceed FS_MAX_FILE_BYTES), -FS_EMFILE (no free open handle),
 *   -FS_EINVAL (malformed path or argument), -FS_EBUSY (open handles at
 *   mount/unmount).
 */

#define FS_BLOCK_SIZE 64
#define FS_MAX_BLOCKS 64
#define FS_MAX_INODES 16
#define FS_MAX_DIRENTS 6
#define FS_MAX_NAME 15
#define FS_MAX_PATH 63
#define FS_MAX_DEPTH 4
#define FS_MAX_OPEN 8
#define FS_MAX_FILE_BLOCKS 32
#define FS_MAX_FILE_BYTES (FS_MAX_FILE_BLOCKS * FS_BLOCK_SIZE)
#define FS_IMAGE_SIZE 8192

#define FS_FILE 1
#define FS_DIR  2

#define FS_ENOENT    1
#define FS_EEXIST    2
#define FS_ENOTDIR   3
#define FS_EISDIR    4
#define FS_ENOTEMPTY 5
#define FS_ENOSPC    6
#define FS_EBADF     7
#define FS_EFBIG     8
#define FS_EMFILE    9
#define FS_EINVAL    10
#define FS_EBUSY     11

typedef struct {
    int type;    /* FS_FILE or FS_DIR */
    size_t size; /* bytes; directories report 0 */
} fs_info;

/* Number of bytes an image occupies (equals FS_IMAGE_SIZE). */
size_t fs_image_size(void);

/* Create an empty file system in `image` (len must be FS_IMAGE_SIZE). */
int fs_format(void *image, size_t len);

/* Prepare a formatted image for use. Every open handle must already be closed. */
int fs_mount(void *image, size_t len);

/* Release the image. Every open handle must already be closed. */
int fs_unmount(void *image);

/* Create a directory / an empty file. The parent directory must exist. */
int fs_mkdir(void *image, const char *path);
int fs_create(void *image, const char *path);

/* Remove a name. unlink accepts files only; rmdir removes empty directories. */
int fs_unlink(void *image, const char *path);
int fs_rmdir(void *image, const char *path);

/* Open a file. Returns a handle >= 0, or a negative -FS_* code. */
int fs_open(void *image, const char *path);

/* Close a handle. Closing an invalid or already closed handle is -FS_EBADF. */
int fs_close(void *image, int fd);

/* Byte access through a handle. Return the number of bytes transferred, or a
 * negative -FS_* code. Zero-length calls transfer nothing and return 0. */
long fs_read(void *image, int fd, void *buf, size_t len, size_t off);
long fs_write(void *image, int fd, const void *buf, size_t len, size_t off);

/* Set the size of an open file. */
int fs_truncate(void *image, int fd, size_t size);

/* Rename a file or directory. Both paths are absolute; the destination's parent
 * must exist. Returns 0 on success, or a negative -FS_* code. */
int fs_rename(void *image, const char *oldpath, const char *newpath);

/* Look up a path without opening it. */
int fs_stat(void *image, const char *path, fs_info *st);

/* Number of free data blocks. */
int fs_free_blocks(void *image);

#endif /* FS_H */
