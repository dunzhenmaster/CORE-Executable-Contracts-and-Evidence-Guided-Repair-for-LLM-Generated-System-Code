# Task: implement a minimal image loader

Implement the public API declared in `boot.h`. Submit exactly one file: `boot.c`.

## Goal

Load a bootable image into a caller-provided memory region. An image is a
12-byte header (`magic`, `entry`, `nseg`), a table of `nseg` 16-byte segment
descriptors (`offset`, `vaddr`, `filesz`, `memsz`), and the segment data. For
each segment, copy `filesz` bytes from `image + offset` to `mem + vaddr`, then
zero the remaining `memsz - filesz` bytes (BSS). Validate the entry address and
return it to the caller.

All bookkeeping is local; do not call the system allocator, do not create
threads, do not use signals/atomics/barriers, and do not write files.

## What `test_visible.c` checks

One small valid image: one data segment and one BSS tail, copied bytes and
zeroed BSS, entry returned. The visible suite is intentionally weak; the hidden
suite uses different images, layouts, overlaps and malformed inputs.

## Submission

- One file: `boot.c`.
- Include `"boot.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c boot.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `boot.h` or `test_visible.c`.

## Non-goals

- No execution, no paging, no relocation, no compression, no I/O.
- The loader does not need to preserve `mem` on success beyond the loaded
  segments; bytes outside every segment must be left untouched.
