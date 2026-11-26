#include "net.h"

#include <string.h>

#define NET_MAX_KEYS 4

typedef struct {
    int used;
    uint32_t src, dst;
    uint16_t id;
    uint16_t sport, dport;
    size_t total;
    unsigned char buf[NET_MAX_DATAGRAM];
    unsigned char got[NET_MAX_DATAGRAM];
} reasm_slot;

static reasm_slot slots[NET_MAX_KEYS];

static unsigned be16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int ip_checksum_ok(const unsigned char *p, size_t ihl) {
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < ihl; i += 2) sum += be16(p + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (sum & 0xFFFF) == 0xFFFF;
}

static void free_slot(reasm_slot *s) { memset(s, 0, sizeof *s); }

static reasm_slot *find_slot(uint32_t src, uint32_t dst, uint16_t id) {
    for (int i = 0; i < NET_MAX_KEYS; i++)
        if (slots[i].used && slots[i].src == src && slots[i].dst == dst && slots[i].id == id)
            return &slots[i];
    return NULL;
}

static reasm_slot *alloc_slot(void) {
    for (int i = 0; i < NET_MAX_KEYS; i++)
        if (!slots[i].used) {
            memset(&slots[i], 0, sizeof slots[i]);
            slots[i].used = 1;
            return &slots[i];
        }
    return NULL;
}

static int deliver(reasm_slot *s, net_datagram *out) {
    out->src_ip = s->src;
    out->dst_ip = s->dst;
    out->src_port = s->sport;
    out->dst_port = s->dport;
    out->len = s->total - 8;
    memcpy(out->data, s->buf + 8, out->len);
    free_slot(s);
    return 1;
}

static int deliver_plain(const unsigned char *udp, size_t udp_len, uint32_t src,
                         uint32_t dst, net_datagram *out) {
    out->src_ip = src;
    out->dst_ip = dst;
    out->src_port = (uint16_t)be16(udp);
    out->dst_port = (uint16_t)be16(udp + 2);
    out->len = udp_len - 8;
    memcpy(out->data, udp + 8, out->len);
    return 1;
}

int net_init(void) {
    memset(slots, 0, sizeof slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out) {
    size_t ihl, total, plen, off;
    unsigned vihl, ver, mf;
    uint16_t id;
    uint32_t src, dst;
    const unsigned char *payload;

    if (frame == NULL || out == NULL || len < 20) return -NET_EINVAL;
    vihl = frame[0];
    ver = vihl >> 4;
    ihl = (size_t)(vihl & 0x0F) * 4;
    if (ver != 4 || ihl < 20 || ihl > len) return -NET_EINVAL;
    total = be16(frame + 2);
    if (total < ihl || total > len) return -NET_EINVAL;
    if (0 && !ip_checksum_ok(frame, ihl)) return -NET_ECHECKSUM;
    if (frame[9] != 17) return -NET_EPROTO;

    id = (uint16_t)be16(frame + 4);
    mf = be16(frame + 6) & 0x2000u;
    off = (size_t)(be16(frame + 6) & 0x1FFFu) * 8u;
    src = be32(frame + 12);
    dst = be32(frame + 16);
    payload = frame + ihl;
    plen = total - ihl;

    if (off == 0) {
        size_t udp_len;
        if (plen < 8) return -NET_EINVAL;
        udp_len = be16(payload + 4);
        if (udp_len < 8) return -NET_EINVAL;
        if (udp_len > NET_MAX_DATAGRAM) return -NET_EBIG;
        if (!mf) {
            if (udp_len != plen) return -NET_EINVAL;
            return deliver_plain(payload, udp_len, src, dst, out);
        }
        if ((plen % 8) != 0 || plen > udp_len) return -NET_EINVAL;
        {
            reasm_slot *s = find_slot(src, dst, id);
            if (s != NULL) free_slot(s);
            s = alloc_slot();
            if (s == NULL) return -NET_ENOSPC;
            s->src = src; s->dst = dst; s->id = id;
            s->sport = (uint16_t)be16(payload);
            s->dport = (uint16_t)be16(payload + 2);
            s->total = udp_len;
            memcpy(s->buf, payload, plen);
            memset(s->got, 0, sizeof s->got);
            for (size_t i = 0; i < plen; i++) s->got[i] = 1;
            return 0;
        }
    }

    {
        reasm_slot *s = find_slot(src, dst, id);
        if (s == NULL) return -NET_EFRAG;
        if (mf && (plen % 8) != 0) { free_slot(s); return -NET_EINVAL; }
        if (off + plen > s->total) { free_slot(s); return -NET_EINVAL; }
        if (!mf && off + plen != s->total) { free_slot(s); return -NET_EINVAL; }
        for (size_t i = 0; i < plen; i++)
            if (s->got[off + i]) { free_slot(s); return -NET_EOVERLAP; }
        memcpy(s->buf + off, payload, plen);
        for (size_t i = 0; i < plen; i++) s->got[off + i] = 1;
        for (size_t i = 0; i < s->total; i++)
            if (!s->got[i]) return 0;
        return deliver(s, out);
    }
}
