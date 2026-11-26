#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net.h"

static unsigned char frame[256];

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }

static void finish_ip_checksum(unsigned char *p, size_t ihl) {
    uint32_t sum = 0;
    p[10] = p[11] = 0;
    for (size_t i = 0; i < ihl; i += 2) sum += ((uint32_t)p[i] << 8) | p[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    put16(p + 10, (unsigned)(~sum & 0xFFFF));
}

int main(void) {
    net_datagram out;
    const unsigned char payload[] = "HELLO";
    size_t ihl = 20, udp_len = 8 + sizeof(payload) - 1, total = ihl + udp_len;

    memset(frame, 0, sizeof frame);
    frame[0] = 0x45;
    put16(frame + 2, (unsigned)total);
    put16(frame + 4, 0x1234);
    put16(frame + 6, 0x0000);
    frame[8] = 64;
    frame[9] = 17;
    frame[12] = 10; frame[13] = 0; frame[14] = 0; frame[15] = 1;
    frame[16] = 10; frame[17] = 0; frame[18] = 0; frame[19] = 2;
    finish_ip_checksum(frame, ihl);
    put16(frame + 20, 1234);
    put16(frame + 22, 5678);
    put16(frame + 24, (unsigned)udp_len);
    put16(frame + 26, 0);
    memcpy(frame + 28, payload, sizeof(payload) - 1);

    if (net_init() != 0) { fprintf(stderr, "FAIL: net_init\n"); return 1; }
    if (net_rx(frame, total, &out) != 1) { fprintf(stderr, "FAIL: datagram not delivered\n"); return 1; }
    if (out.src_ip != 0x0A000001u || out.dst_ip != 0x0A000002u) { fprintf(stderr, "FAIL: addresses\n"); return 1; }
    if (out.src_port != 1234 || out.dst_port != 5678) { fprintf(stderr, "FAIL: ports\n"); return 1; }
    if (out.len != sizeof(payload) - 1 || memcmp(out.data, payload, out.len) != 0) {
        fprintf(stderr, "FAIL: payload\n");
        return 1;
    }
    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
