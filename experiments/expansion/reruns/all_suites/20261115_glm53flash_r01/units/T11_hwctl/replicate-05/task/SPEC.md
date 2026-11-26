# Task: implement a minimal DMA controller model

Implement the public API declared in `hc.h`. Submit exactly one file: `hc.c`.

## Goal

Model a controller with MMIO registers, a 4-entry descriptor ring and a 4-entry
completion queue. The driver enables the controller, submits buffer ranges,
rings the doorbell, and advances the device with `hc_run()`. Each completed
descriptor produces one completion `(addr, status=0)` in FIFO order. The device
never reads or writes the buffer contents.

`hc_init()` resets the controller. MMIO reads/writes follow the register map in
`hc.h`. Errors are returned as negative `-HC_*` codes.

Do not call the system allocator, create threads, use signals/atomics/barriers,
or write the host file system. All state lives in fixed static tables.

## What `test_visible.c` checks

One small run: enable, submit two ranges, ring the doorbell, run the device, pop
the two completions in order, then reset. The visible suite is intentionally
weak; the hidden suite uses different interleavings, ring/CQ pressure, resets and
MMIO edge cases.

## Submission

- One file: `hc.c`.
- Include `"hc.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c hc.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `hc.h` or `test_visible.c`.

## Non-goals

- No real DMA, no buffer copying, no interrupts delivered to a CPU, no timers, no I/O.
