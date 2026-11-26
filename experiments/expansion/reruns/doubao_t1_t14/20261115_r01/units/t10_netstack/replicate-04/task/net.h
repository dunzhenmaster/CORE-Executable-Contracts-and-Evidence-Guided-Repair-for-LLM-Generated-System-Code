#ifndef NET_H
#define NET_H

#include <stddef.h>
#include <stdint.h>

/*
 * Tiny IPv4/UDP receive path with fragment reassembly (deterministic, no I/O).
 *
 * Frames start at the IPv4 header; there is no Ethernet header. The IPv4 header
 * is 20..60 bytes (IHL), the protocol is UDP (17). UDP checksums are not
 * verified in this task. The caller drives the stack with net_rx().
 *
 * net_rx() returns:
 *   1  a complete datagram was delivered in *out
 *   0  a fragment was accepted; more fragments are needed
 *   a negative -NET_* code  the frame/datagram was dropped
 *
 * IP header layout (big-endian):
 *   [0] version/IHL  [1] DSCP  [2..3] total length  [4..5] id
 *   [6..7] flags/fragment offset  [8] TTL  [9] protocol  [10..11] checksum
 *   [12..15] source  [16..19] destination
 * UDP header: [0..1] source port [2..3] destination port [4..5] length
 *             [6..7] checksum (ignored)
 */

#define NET_MAX_DATAGRAM 1024

#define NET_EINVAL     1   /* malformed header, length or fragment */
#define NET_ECHECKSUM  2   /* IPv4 header checksum mismatch */
#define NET_EPROTO     3   /* not UDP */
#define NET_EFRAG      4   /* fragment without a matching first fragment */
#define NET_EOVERLAP   5   /* a fragment overlaps bytes already received */
#define NET_ENOSPC     6   /* no free reassembly slot */
#define NET_EBIG       7   /* datagram larger than NET_MAX_DATAGRAM */

typedef struct {
    uint32_t src_ip;      /* host byte order */
    uint32_t dst_ip;
    uint16_t src_port;
    uint16_t dst_port;
    size_t len;           /* UDP payload bytes (without the 8-byte UDP header) */
    unsigned char data[NET_MAX_DATAGRAM];
} net_datagram;

/* Reset every reassembly slot. Returns 0. */
int net_init(void);

/*
 * Process one IPv4 frame of `len` bytes. On delivery, fill *out and return 1;
 * on an accepted fragment return 0; on a drop return a negative -NET_* code.
 */
int net_rx(const unsigned char *frame, size_t len, net_datagram *out);

#endif /* NET_H */
