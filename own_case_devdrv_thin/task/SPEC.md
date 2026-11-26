# Task: implement a block cache and register layer for a device

Implement the functions declared in `cachedev.h`. Submit exactly one file: `cachedev.c`.

The layer sits between a driver and a simulated device: the caller owns the device's memory and may change it
at any time (a DMA write), and the driver reaches the device through a block cache and through 32-bit device
registers. Completion callbacks fire from inside `cd_flush()`. Read `cachedev.h` for the model, the guarantees
of the cache path, the register width and the callback behaviour. Implement:

- `cd_init`, `cd_read`, `cd_write`, `cd_flush`
- `cd_reg_write`, `cd_reg_read`
- `cd_submit`, `cd_dirty_lines`, `cd_pending_requests`

Write a reasonable, self-contained layer. All bookkeeping must live in fixed tables or in statics owned by the
layer; do not call the system allocator, do not create threads, and do not use signals.

## What `test_visible.c` checks

It is a small smoke test. It writes a few bytes through the cache, checks that device memory still holds its
old content before the flush, flushes, checks that device memory now holds the written bytes, and reads them
back through the cache. Passing it only means the code compiles and the basic path runs; it does not
establish correctness.

## Submission

- One file: `cachedev.c`, including `"cachedev.h"`.
- Compile with the visible test; it must print `VISIBLE TESTS PASSED`.
- Do not modify `cachedev.h` or `test_visible.c`.
