#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/net.h"

static unsigned char fbuf[512] __attribute__((aligned(8)));
static unsigned char ubuf[NET_MAX_DATAGRAM] __attribute__((aligned(8)));
static int failures, checks;

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static unsigned get16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static void ip_ck(unsigned char *p, size_t ihl) {
    uint32_t sum = 0;
    p[10] = p[11] = 0;
    for (size_t i = 0; i < ihl; i += 2) sum += get16(p + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    put16(p + 10, (unsigned)(~sum & 0xFFFF));
}
static void make_udp(size_t total, unsigned sp, unsigned dp, const unsigned char *d, size_t dl) {
    memset(ubuf, 0, total); put16(ubuf, sp); put16(ubuf + 2, dp); put16(ubuf + 4, (unsigned)total);
    if (dl && d) memcpy(ubuf + 8, d, dl);
}
static size_t build(uint16_t id, size_t off, unsigned mf, size_t plen, size_t ihl) {
    memset(fbuf, 0, ihl + plen);
    fbuf[0] = (unsigned char)(0x40 | (ihl / 4));
    put16(fbuf + 2, (unsigned)(ihl + plen)); put16(fbuf + 4, id);
    put16(fbuf + 6, (unsigned)((mf ? 0x2000u : 0u) | (off / 8)));
    fbuf[8] = 64; fbuf[9] = 17;
    fbuf[12] = 10; fbuf[15] = 1; fbuf[16] = 10; fbuf[19] = 2;
    ip_ck(fbuf, ihl); memcpy(fbuf + ihl, ubuf + off, plen);
    return ihl + plen;
}
static void check(const char *n, int c) { checks++; printf("%s %s\n", c ? "PASS" : "FAIL", n); if (!c) failures++; }
static int rx(net_datagram *o, uint16_t id, size_t off, unsigned mf, size_t plen, size_t ihl) {
    size_t n = build(id, off, mf, plen, ihl); return net_rx(fbuf, n, o);
}

int main(void) {
    net_datagram out;
    unsigned char d[24];
    size_t n;
    memset(d, 0x5A, sizeof d);

    check("init", net_init() == 0);
    make_udp(13, 1234, 5678, (const unsigned char *)"HELLO", 5);
    n = build(1, 0, 0, 13, 20);
    check("plain_rc", net_rx(fbuf, n, &out) == 1);
    check("plain_ports", out.src_port == 1234 && out.dst_port == 5678);
    check("plain_payload", out.len == 5 && memcmp(out.data, "HELLO", 5) == 0);
    check("plain_addrs", out.src_ip == 0x0A000001u && out.dst_ip == 0x0A000002u);
    n = build(2, 0, 0, 13, 24);
    check("ihl24", net_rx(fbuf, n + 3, &out) == 1);
    check("ihl24_payload", out.len == 5 && memcmp(out.data, "HELLO", 5) == 0);

    n = build(3, 0, 0, 13, 20); fbuf[0] = 0x55;
    check("bad_version", net_rx(fbuf, n, &out) == -NET_EINVAL);
    n = build(4, 0, 0, 13, 20); fbuf[0] = 0x44;
    check("short_ihl", net_rx(fbuf, n, &out) == -NET_EINVAL);
    n = build(5, 0, 0, 13, 20); put16(fbuf + 2, 19);
    check("total_below_ihl", net_rx(fbuf, n, &out) == -NET_EINVAL);
    n = build(6, 0, 0, 13, 20); put16(fbuf + 2, (unsigned)(n + 1));
    check("total_above_len", net_rx(fbuf, n, &out) == -NET_EINVAL);
    n = build(7, 0, 0, 13, 20); fbuf[10] ^= 0xFF;
    check("bad_checksum", net_rx(fbuf, n, &out) == -NET_ECHECKSUM);
    n = build(8, 0, 0, 13, 20); fbuf[9] = 6; ip_ck(fbuf, 20);
    check("bad_proto", net_rx(fbuf, n, &out) == -NET_EPROTO);
    n = build(9, 0, 0, 13, 20);
    check("short_frame", net_rx(fbuf, 10, &out) == -NET_EINVAL);
    check("null_frame", net_rx(NULL, n, &out) == -NET_EINVAL);
    check("null_out", net_rx(fbuf, n, NULL) == -NET_EINVAL);

    check("init_frag", net_init() == 0);
    make_udp(32, 111, 222, d, 24);
    check("frag_first", rx(&out, 10, 0, 1, 16, 20) == 0);
    check("frag_middle", rx(&out, 10, 16, 1, 8, 20) == 0);
    check("frag_last", rx(&out, 10, 24, 0, 8, 20) == 1);
    check("frag_payload", out.len == 24 && memcmp(out.data, d, 24) == 0);
    check("frag_ports", out.src_port == 111 && out.dst_port == 222);
    make_udp(13, 1, 2, (const unsigned char *)"X", 1);
    check("frag_freed", rx(&out, 10, 0, 0, 13, 20) == 1);

    check("init_ooo", net_init() == 0);
    make_udp(32, 7, 8, d, 24);
    check("ooo_first", rx(&out, 11, 0, 1, 16, 20) == 0);
    check("ooo_last", rx(&out, 11, 24, 0, 8, 20) == 0);
    check("ooo_middle", rx(&out, 11, 16, 1, 8, 20) == 1);
    check("ooo_payload", out.len == 24 && memcmp(out.data, d, 24) == 0);

    check("init_dup", net_init() == 0);
    make_udp(32, 3, 4, d, 24);
    check("dup_first", rx(&out, 12, 0, 1, 16, 20) == 0);
    check("dup_middle", rx(&out, 12, 16, 1, 8, 20) == 0);
    check("dup_overlap", rx(&out, 12, 16, 1, 8, 20) == -NET_EOVERLAP);
    check("dup_freed", rx(&out, 12, 24, 0, 8, 20) == -NET_EFRAG);

    check("init_conf", net_init() == 0);
    make_udp(32, 3, 4, d, 24);
    check("conf_first", rx(&out, 13, 0, 1, 16, 20) == 0);
    check("conf_short_last", rx(&out, 13, 16, 0, 8, 20) == -NET_EINVAL);
    check("conf_freed", rx(&out, 13, 24, 0, 8, 20) == -NET_EFRAG);
    check("no_first", rx(&out, 14, 8, 0, 24, 20) == -NET_EFRAG);

    check("init_cap", net_init() == 0);
    for (uint16_t id = 20; id < 24; id++) {
        make_udp(16, id, 9, d, 8);
        check("cap_first", rx(&out, id, 0, 1, 8, 20) == 0);
    }
    make_udp(16, 99, 9, d, 8);
    check("cap_fifth", rx(&out, 24, 0, 1, 8, 20) == -NET_ENOSPC);
    for (uint16_t id = 20; id < 24; id++) {
        make_udp(16, id, 9, d, 8);
        check("cap_deliver", rx(&out, id, 8, 0, 8, 20) == 1);
    }
    make_udp(16, 1, 2, d, 8);
    check("cap_after_deliver", rx(&out, 25, 0, 1, 8, 20) == 0);

    check("init_mal", net_init() == 0);
    make_udp(32, 1, 2, d, 24);
    check("mal_mf_align", rx(&out, 30, 0, 1, 12, 20) == -NET_EINVAL);
    make_udp(24, 1, 2, d, 16);
    check("mal_first", rx(&out, 31, 0, 1, 16, 20) == 0);
    check("mal_over_total", rx(&out, 31, 16, 0, 16, 20) == -NET_EINVAL);
    make_udp(16, 1, 2, d, 8); put16(ubuf + 4, 7);
    check("mal_udp_small", rx(&out, 32, 0, 0, 7, 20) == -NET_EINVAL);
    make_udp(16, 1, 2, d, 8); put16(ubuf + 4, NET_MAX_DATAGRAM + 1);
    check("mal_udp_big", rx(&out, 33, 0, 1, 8, 20) == -NET_EBIG);
    make_udp(16, 1, 2, d, 8); put16(ubuf + 4, 20);
    check("mal_udp_len", rx(&out, 34, 0, 0, 8, 20) == -NET_EINVAL);

    printf("%d/%d PROBE CHECK(S) FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
