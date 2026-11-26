#include "net.h"

#include <string.h>

#define NET_IPV4_MIN_HDR   20u
#define NET_PROTO_UDP      17u
#define NET_UDP_HDR_LEN    8u
#define NET_DGRAM_MAX      (NET_MAX_DATAGRAM + NET_UDP_HDR_LEN)
#define NET_FRAG_UNIT      8u
#define NET_REASS_SLOTS    8u

typedef struct {
    int used;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    size_t total_len;                    /* UDP header + payload bytes */
    size_t received;
    unsigned char data[NET_DGRAM_MAX];   /* whole UDP datagram */
    unsigned char present[NET_DGRAM_MAX];
} net_reass_slot;

static net_reass_slot g_reass[NET_REASS_SLOTS];

static uint16_t read_be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static int ip_checksum_ok(const unsigned char *hdr, size_t ihl)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < ihl; i += 2)
        sum += ((uint32_t)hdr[i] << 8) | (uint32_t)hdr[i + 1];
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return sum == 0xFFFFu;
}

static net_reass_slot *reass_find(uint32_t src_ip, uint32_t dst_ip,
                                  uint16_t id)
{
    size_t i;

    for (i = 0; i < NET_REASS_SLOTS; ++i) {
        net_reass_slot *s = &g_reass[i];
        if (s->used && s->src_ip == src_ip && s->dst_ip == dst_ip &&
            s->id == id)
            return s;
    }
    return NULL;
}

static net_reass_slot *reass_alloc(uint32_t src_ip, uint32_t dst_ip,
                                   uint16_t id, size_t total_len)
{
    size_t i;

    for (i = 0; i < NET_REASS_SLOTS; ++i) {
        net_reass_slot *s = &g_reass[i];
        if (!s->used) {
            s->used = 1;
            s->src_ip = src_ip;
            s->dst_ip = dst_ip;
            s->id = id;
            s->total_len = total_len;
            s->received = 0;
            memset(s->present, 0, total_len);
            return s;
        }
    }
    return NULL;
}

static int reass_deliver(net_reass_slot *s, net_datagram *out)
{
    size_t payload_len = s->total_len - NET_UDP_HDR_LEN;

    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = read_be16(s->data);
    out->dst_port = read_be16(s->data + 2);
    out->len = payload_len;
    if (payload_len)
        memcpy(out->data, s->data + NET_UDP_HDR_LEN, payload_len);
    s->used = 0;
    return 1;
}

int net_init(void)
{
    memset(g_reass, 0, sizeof g_reass);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    size_t ihl, total, ip_payload, frag_len, frag_off, udp_len, i;
    uint32_t src_ip, dst_ip, flags_off;
    uint16_t id;
    int mf, df;

    if (frame == NULL || out == NULL)
        return -NET_EINVAL;
    if (len < NET_IPV4_MIN_HDR)
        return -NET_EINVAL;
    if ((frame[0] >> 4) != 4)
        return -NET_EINVAL;

    ihl = (size_t)(frame[0] & 0x0Fu) * 4u;
    if (ihl < NET_IPV4_MIN_HDR || ihl > len)
        return -NET_EINVAL;

    total = read_be16(frame + 2);
    if (total < ihl || total > len)
        return -NET_EINVAL;
    if (!ip_checksum_ok(frame, ihl))
        return -NET_ECHECKSUM;
    if (frame[9] != NET_PROTO_UDP)
        return -NET_EPROTO;

    flags_off = read_be16(frame + 6);
    df = (flags_off & 0x4000u) != 0;
    mf = (flags_off & 0x2000u) != 0;
    frag_off = (size_t)(flags_off & 0x1FFFu) * NET_FRAG_UNIT;
    if (df && (mf || frag_off != 0))
        return -NET_EINVAL;

    ip_payload = total - ihl;
    frag_len = ip_payload;
    if (frag_len == 0)
        return -NET_EINVAL;

    src_ip = ((uint32_t)frame[12] << 24) | ((uint32_t)frame[13] << 16) |
             ((uint32_t)frame[14] << 8) | (uint32_t)frame[15];
    dst_ip = ((uint32_t)frame[16] << 24) | ((uint32_t)frame[17] << 16) |
             ((uint32_t)frame[18] << 8) | (uint32_t)frame[19];
    id = read_be16(frame + 4);

    if (frag_off == 0 && !mf) {
        /* Unfragmented datagram: deliver directly. */
        if (frag_len < NET_UDP_HDR_LEN)
            return -NET_EINVAL;
        udp_len = read_be16(frame + ihl + 4);
        if (udp_len < NET_UDP_HDR_LEN)
            return -NET_EINVAL;
        if (udp_len > frag_len)
            return -NET_EINVAL;
        if (udp_len - NET_UDP_HDR_LEN > NET_MAX_DATAGRAM)
            return -NET_EBIG;

        out->src_ip = src_ip;
        out->dst_ip = dst_ip;
        out->src_port = read_be16(frame + ihl);
        out->dst_port = read_be16(frame + ihl + 2);
        out->len = udp_len - NET_UDP_HDR_LEN;
        if (out->len)
            memcpy(out->data, frame + ihl + NET_UDP_HDR_LEN, out->len);
        return 1;
    }

    if (frag_off == 0) {
        /* First fragment: it must carry the whole UDP header. */
        net_reass_slot *s;

        if (frag_len < NET_UDP_HDR_LEN)
            return -NET_EINVAL;
        if (mf && (frag_len % NET_FRAG_UNIT) != 0)
            return -NET_EINVAL;

        udp_len = read_be16(frame + ihl + 4);
        if (udp_len < NET_UDP_HDR_LEN)
            return -NET_EINVAL;
        if (udp_len - NET_UDP_HDR_LEN > NET_MAX_DATAGRAM)
            return -NET_EBIG;
        if (frag_len > udp_len)
            return -NET_EINVAL;

        /* Bytes [0, frag_len) always overlap an existing first fragment. */
        if (reass_find(src_ip, dst_ip, id) != NULL)
            return -NET_EOVERLAP;

        s = reass_alloc(src_ip, dst_ip, id, udp_len);
        if (s == NULL)
            return -NET_ENOSPC;

        memcpy(s->data, frame + ihl, frag_len);
        memset(s->present, 1, frag_len);
        s->received = frag_len;
        if (s->received == s->total_len)
            return reass_deliver(s, out);
        return 0;
    }

    /* Non-first fragment: needs an already started first fragment. */
    {
        net_reass_slot *s = reass_find(src_ip, dst_ip, id);

        if (s == NULL)
            return -NET_EFRAG;
        if (mf && (frag_len % NET_FRAG_UNIT) != 0)
            return -NET_EINVAL;
        if (frag_off >= s->total_len)
            return -NET_EINVAL;
        if (frag_len > s->total_len - frag_off)
            return -NET_EINVAL;

        for (i = 0; i < frag_len; ++i) {
            if (s->present[frag_off + i])
                return -NET_EOVERLAP;
        }

        memcpy(s->data + frag_off, frame + ihl, frag_len);
        for (i = 0; i < frag_len; ++i)
            s->present[frag_off + i] = 1;
        s->received += frag_len;
        if (s->received == s->total_len)
            return reass_deliver(s, out);
        return 0;
    }
}
