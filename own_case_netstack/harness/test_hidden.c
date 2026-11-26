#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/net.h"

static unsigned char fbuf[512] __attribute__((aligned(8)));
static unsigned char ubuf[NET_MAX_DATAGRAM] __attribute__((aligned(8)));
static char why[200];

static int fail(const char *m) { snprintf(why, sizeof why, "%s", m); return 0; }
#define CHECK(c, m) do { if (!(c)) return fail(m); } while (0)

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static unsigned get16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }

static void ip_ck(unsigned char *p, size_t ihl) {
    uint32_t sum = 0;
    p[10] = p[11] = 0;
    for (size_t i = 0; i < ihl; i += 2) sum += get16(p + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    put16(p + 10, (unsigned)(~sum & 0xFFFF));
}

static void make_udp(size_t total, unsigned sport, unsigned dport,
                     const unsigned char *data, size_t dlen) {
    memset(ubuf, 0, total);
    put16(ubuf, sport);
    put16(ubuf + 2, dport);
    put16(ubuf + 4, (unsigned)total);
    if (dlen > 0 && data != NULL) memcpy(ubuf + 8, data, dlen);
}

static size_t build(uint16_t id, size_t off, unsigned mf, size_t plen, size_t ihl) {
    memset(fbuf, 0, ihl + plen);
    fbuf[0] = (unsigned char)(0x40 | (ihl / 4));
    put16(fbuf + 2, (unsigned)(ihl + plen));
    put16(fbuf + 4, id);
    put16(fbuf + 6, (unsigned)((mf ? 0x2000u : 0u) | (off / 8)));
    fbuf[8] = 64;
    fbuf[9] = 17;
    fbuf[12] = 10; fbuf[13] = 0; fbuf[14] = 0; fbuf[15] = 1;
    fbuf[16] = 10; fbuf[17] = 0; fbuf[18] = 0; fbuf[19] = 2;
    ip_ck(fbuf, ihl);
    memcpy(fbuf + ihl, ubuf + off, plen);
    return ihl + plen;
}

static int rx(net_datagram *out, uint16_t id, size_t off, unsigned mf, size_t plen, size_t ihl) {
    size_t n = build(id, off, mf, plen, ihl);
    return net_rx(fbuf, n, out);
}

static int test_basic_and_header(void) {
    net_datagram out;
    size_t n;

    CHECK(net_init() == 0, "init");
    make_udp(13, 1234, 5678, (const unsigned char *)"HELLO", 5);
    n = build(1, 0, 0, 13, 20);
    CHECK(net_rx(fbuf, n, &out) == 1, "plain datagram not delivered");
    CHECK(out.src_ip == 0x0A000001u && out.dst_ip == 0x0A000002u, "addresses");
    CHECK(out.src_port == 1234 && out.dst_port == 5678, "ports");
    CHECK(out.len == 5 && memcmp(out.data, "HELLO", 5) == 0, "payload");

    /* IHL 24 with options and four trailing bytes in the frame */
    n = build(2, 0, 0, 13, 24);
    CHECK(net_rx(fbuf, n + 4, &out) == 1, "IHL 24 / trailing bytes");
    CHECK(out.len == 5 && memcmp(out.data, "HELLO", 5) == 0, "IHL 24 payload");

    n = build(3, 0, 0, 13, 20);
    fbuf[0] = 0x55;
    CHECK(net_rx(fbuf, n, &out) == -NET_EINVAL, "bad version accepted");
    n = build(4, 0, 0, 13, 20);
    fbuf[0] = 0x44; /* IHL 16 */
    CHECK(net_rx(fbuf, n, &out) == -NET_EINVAL, "short IHL accepted");
    n = build(5, 0, 0, 13, 20);
    put16(fbuf + 2, 19);
    CHECK(net_rx(fbuf, n, &out) == -NET_EINVAL, "total < IHL accepted");
    n = build(6, 0, 0, 13, 20);
    put16(fbuf + 2, (unsigned)(n + 1));
    CHECK(net_rx(fbuf, n, &out) == -NET_EINVAL, "total > len accepted");
    n = build(7, 0, 0, 13, 20);
    fbuf[10] ^= 0xFF;
    CHECK(net_rx(fbuf, n, &out) == -NET_ECHECKSUM, "bad checksum accepted");
    n = build(8, 0, 0, 13, 20);
    fbuf[9] = 6; /* ICMP */
    ip_ck(fbuf, 20);
    CHECK(net_rx(fbuf, n, &out) == -NET_EPROTO, "non-UDP accepted");
    return 1;
}

static int test_fragment_in_order(void) {
    net_datagram out;
    unsigned char data[24];
    for (int i = 0; i < 24; i++) data[i] = (unsigned char)(0x41 + i);
    CHECK(net_init() == 0, "init");
    make_udp(32, 111, 222, data, 24);
    CHECK(rx(&out, 10, 0, 1, 16, 20) == 0, "first fragment not accepted");
    CHECK(rx(&out, 10, 16, 1, 8, 20) == 0, "middle fragment not accepted");
    CHECK(rx(&out, 10, 24, 0, 8, 20) == 1, "last fragment did not deliver");
    CHECK(out.len == 24 && memcmp(out.data, data, 24) == 0, "reassembled payload");
    CHECK(out.src_port == 111 && out.dst_port == 222, "reassembled ports");
    /* slot was freed: a new datagram with the same id works */
    make_udp(13, 1, 2, (const unsigned char *)"X", 1);
    CHECK(rx(&out, 10, 0, 0, 13, 20) == 1, "slot not freed after delivery");
    return 1;
}

static int test_fragment_out_of_order(void) {
    net_datagram out;
    unsigned char data[24];
    for (int i = 0; i < 24; i++) data[i] = (unsigned char)(0x61 + i);
    CHECK(net_init() == 0, "init");
    make_udp(32, 7, 8, data, 24);
    CHECK(rx(&out, 11, 0, 1, 16, 20) == 0, "first");
    CHECK(rx(&out, 11, 24, 0, 8, 20) == 0, "last before middle");
    CHECK(rx(&out, 11, 16, 1, 8, 20) == 1, "out-of-order completion");
    CHECK(out.len == 24 && memcmp(out.data, data, 24) == 0, "out-of-order payload");
    /* a duplicate middle fragment before completion resets the slot */
    CHECK(net_init() == 0, "init2");
    CHECK(rx(&out, 12, 0, 1, 16, 20) == 0, "first2");
    CHECK(rx(&out, 12, 16, 1, 8, 20) == 0, "middle2");
    CHECK(rx(&out, 12, 16, 1, 8, 20) == -NET_EOVERLAP, "duplicate not rejected");
    CHECK(rx(&out, 12, 24, 0, 8, 20) == -NET_EFRAG, "slot survived an overlap");
    return 1;
}

static int test_overlap_and_conflict(void) {
    net_datagram out;
    unsigned char data[24];
    memset(data, 0x5A, sizeof data);
    CHECK(net_init() == 0, "init");
    make_udp(32, 3, 4, data, 24);
    CHECK(rx(&out, 20, 0, 1, 16, 20) == 0, "first");
    CHECK(rx(&out, 20, 8, 0, 24, 20) == -NET_EOVERLAP, "overlap not rejected");
    CHECK(rx(&out, 20, 24, 0, 8, 20) == -NET_EFRAG, "overlap kept the slot");

    CHECK(net_init() == 0, "init2");
    make_udp(32, 3, 4, data, 24);
    CHECK(rx(&out, 21, 0, 1, 16, 20) == 0, "first2");
    CHECK(rx(&out, 21, 16, 0, 8, 20) == -NET_EINVAL, "short last fragment accepted");
    CHECK(rx(&out, 21, 24, 0, 8, 20) == -NET_EFRAG, "conflict kept the slot");

    CHECK(rx(&out, 22, 8, 0, 24, 20) == -NET_EFRAG, "non-first without slot accepted");
    return 1;
}

static int test_capacity_and_isolation(void) {
    net_datagram out;
    unsigned char d[8];
    memset(d, 0x33, sizeof d);
    CHECK(net_init() == 0, "init");
    for (uint16_t id = 30; id < 34; id++) {
        make_udp(16, id, 100, d, 8);
        CHECK(rx(&out, id, 0, 1, 8, 20) == 0, "first of a key");
    }
    make_udp(16, 99, 100, d, 8);
    CHECK(rx(&out, 34, 0, 1, 8, 20) == -NET_ENOSPC, "fifth key accepted");
    for (uint16_t id = 30; id < 34; id++) {
        make_udp(16, id, 100, d, 8);
        CHECK(rx(&out, id, 8, 0, 8, 20) == 1, "existing key broken by ENOSPC");
        CHECK(out.len == 8 && memcmp(out.data, d, 8) == 0, "key payload");
    }
    make_udp(16, 1, 2, d, 8);
    CHECK(rx(&out, 34, 0, 1, 8, 20) == 0, "slots not freed after four deliveries");
    CHECK(net_init() == 0, "init2");
    make_udp(16, 1, 2, d, 8);
    CHECK(rx(&out, 34, 0, 1, 8, 20) == 0, "init did not free slots");
    return 1;
}

static int test_malformed_fragments(void) {
    net_datagram out;
    unsigned char d[24];
    memset(d, 0x44, sizeof d);
    CHECK(net_init() == 0, "init");
    make_udp(32, 1, 2, d, 24);
    CHECK(rx(&out, 40, 0, 1, 12, 20) == -NET_EINVAL, "non-multiple-of-8 MF accepted");
    make_udp(24, 1, 2, d, 16);
    CHECK(rx(&out, 41, 0, 1, 16, 20) == 0, "first");
    CHECK(rx(&out, 41, 16, 0, 16, 20) == -NET_EINVAL, "offset+len > total accepted");
    make_udp(7, 1, 2, d, 0);
    put16(ubuf + 4, 7);
    CHECK(rx(&out, 42, 0, 0, 7, 20) == -NET_EINVAL, "UDP length 7 accepted");
    make_udp(16, 1, 2, d, 8);
    put16(ubuf + 4, NET_MAX_DATAGRAM + 1);
    CHECK(rx(&out, 43, 0, 1, 8, 20) == -NET_EBIG, "oversized UDP length accepted");
    make_udp(16, 1, 2, d, 8);
    put16(ubuf + 4, 20);
    CHECK(rx(&out, 44, 0, 0, 8, 20) == -NET_EINVAL, "UDP length != IP payload accepted");
    return 1;
}

static int test_error_precedence(void) {
    net_datagram out;
    size_t n;
    CHECK(net_init() == 0, "init");
    make_udp(13, 1, 2, (const unsigned char *)"A", 1);
    n = build(50, 0, 0, 13, 20);
    fbuf[9] = 6; /* proto changed after the checksum was computed */
    CHECK(net_rx(fbuf, n, &out) == -NET_ECHECKSUM, "checksum did not precede proto");
    n = build(51, 0, 0, 13, 20);
    fbuf[9] = 6;
    ip_ck(fbuf, 20);
    CHECK(net_rx(fbuf, n, &out) == -NET_EPROTO, "proto did not precede UDP semantics");
    n = build(52, 0, 0, 13, 20);
    CHECK(net_rx(fbuf, 10, &out) == -NET_EINVAL, "short frame accepted");
    return 1;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        {"basic_and_header", test_basic_and_header},
        {"fragment_in_order", test_fragment_in_order},
        {"fragment_out_of_order", test_fragment_out_of_order},
        {"overlap_and_conflict", test_overlap_and_conflict},
        {"capacity_and_isolation", test_capacity_and_isolation},
        {"malformed_fragments", test_malformed_fragments},
        {"error_precedence", test_error_precedence},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        why[0] = '\0';
        if (tests[i].fn()) printf("[PASS] %s\n", tests[i].name);
        else { printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown"); failed++; }
    }
    if (failed) { printf("%d HIDDEN TEST(S) FAILED\n", failed); return 1; }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
