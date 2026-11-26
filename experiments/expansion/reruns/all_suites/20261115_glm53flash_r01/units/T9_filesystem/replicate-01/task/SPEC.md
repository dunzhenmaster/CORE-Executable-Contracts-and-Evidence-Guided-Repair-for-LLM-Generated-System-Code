# Task: implement a tiny in-memory file system

Implement the public API declared in `fs.h`. Submit exactly one file: `fs.c`.

## Goal

Build a deterministic in-memory file system over a caller-provided image of
`FS_IMAGE_SIZE` bytes. The file system has a root directory `/`, nested
directories, files addressed by absolute paths, and open handles. A file is a
byte sequence that can be read, written and truncated through an open handle.
All state must live in the image.

Keep it simple: no real I/O, no block-device driver, no journaling, no
permissions, no symlinks, no rename. Do not call the system allocator, do not
create threads, do not use signals/atomics/barriers, and do not write files.

## What `test_visible.c` checks

One happy path: format, mount, create a directory, create a file, write five
bytes through a handle, read them back, stat the file, close, unlink, rmdir, and
check the free-block count. The visible suite is intentionally weak; the hidden
suite exercises malformed paths, limits, unlinked-but-open files, truncation,
holes, and block accounting.

## Submission

- One file: `fs.c`.
- Include `"fs.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c fs.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `fs.h` or `test_visible.c`.

## Non-goals

- No persistence beyond the image bytes: writing the image elsewhere is the
  caller's job.
- No directory listing API; a directory is observable through path lookup only.
- No permissions, ownership, timestamps, rename, symlinks or hard links.
