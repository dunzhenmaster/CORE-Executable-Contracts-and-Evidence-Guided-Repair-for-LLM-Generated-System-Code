# Task: implement a tiny IPv4/UDP receive path

Implement the public API declared in `net.h`. Submit exactly one file: `net.c`.

## Goal

Process IPv4 frames that carry UDP datagrams, including fragmentation. A frame
starts at the IPv4 header, is big-endian, and is at most `NET_MAX_DATAGRAM` bytes
of UDP payload. Fragments of one datagram must be reassembled in a fixed table;
when every byte of the datagram is present, deliver it once and free the slot.

`net_rx()` returns 1 on delivery, 0 when a fragment was accepted but the datagram
is incomplete, and a negative `-NET_*` code when the frame or datagram is dropped.
`net_init()` resets all state.

Do not call the system allocator, create threads, use signals/atomics/barriers, or
write the host file system. All state lives in fixed static tables.

## What `test_visible.c` checks

One small, unfragmented UDP datagram: header checksum, ports, source/destination
addresses and payload. The visible suite is intentionally weak; the hidden suite
uses different lengths, fragment orders, overlaps, malformed headers and table
pressure.

## Submission

- One file: `net.c`.
- Include `"net.h"`.
- Compile: `gcc -std=c11 -Wall -Wextra -I task task/test_visible.c net.c -o visible`
  and run `./visible`; it must print `VISIBLE TESTS PASSED`.
- Do not modify `net.h` or `test_visible.c`.

## Non-goals

- No Ethernet/ARP/ICMP, no UDP checksum verification, no sending, no timers, no I/O.
- No IPv6, no IP options processing beyond skipping the IHL bytes.
