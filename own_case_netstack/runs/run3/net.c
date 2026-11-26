#include "net.h"

#include <string.h>

#define IPV4_VERSION 4u
#define IP_HDR_MIN 20u
#define IP_HDR_MAX 60u
#define IP_PROTO_UDP 17u
#define UDP_HDR_LEN 8u

#define REASM_SLOTS 8

typedef struct {
    int used;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t payload_len;   /* UDP payload bytes of the whole datagram */
    uint32_t received;      /* payload bytes currently present */
    unsigned char present[NET_MAX_DATAGRAM / 8]; /* one bit per payload byte */
    unsigned char data[NET_MAX_DATAGRAM];
} reasm_slot;

static reasm_slot g_slots[REASM_SLOTS];

static unsigned rd16(const unsigned char *p)
{
    return ((unsigned)p[0] << 8) | (unsigned)p[1];
}

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t ip_header_sum(const unsigned char *p, unsigned len)
{
    uint32_t sum = 0;
    unsigned i;

    for (i = 0; i + 1u < len; i += 2u)
        sum += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1u];
    if (i < len)
        sum += (uint32_t)p[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return sum;
}

static int bits_any(const unsigned char *bits, unsigned start, unsigned end)
{
    unsigned i = start;

    while (i < end) {
        if ((i & 7u) == 0u && i + 8u <= end) {
            if (bits[i >> 3] != 0u)
                return 1;
            i += 8u;
        } else {
            if ((bits[i >> 3] & (unsigned char)(1u << (i & 7u))) != 0u)
                return 1;
            i++;
        }
    }
    return 0;
}

static void bits_fill(unsigned char *bits, unsigned start, unsigned end)
{
    unsigned i = start;

    while (i < end) {
        if ((i & 7u) == 0u && i + 8u <= end) {
            bits[i >> 3] = 0xFFu;
            i += 8u;
        } else {
            bits[i >> 3] |= (unsigned char)(1u << (i & 7u));
            i++;
        }
    }
}

static reasm_slot *slot_find(uint32_t src, uint32_t dst, unsigned id)
{
    unsigned i;

    for (i = 0; i < REASM_SLOTS; i++) {
        if (g_slots[i].used && g_slots[i].src_ip == src &&
            g_slots[i].dst_ip == dst && g_slots[i].id == (uint16_t)id)
            return &g_slots[i];
    }
    return NULL;
}

static reasm_slot *slot_alloc(void)
{
    unsigned i;

    for (i = 0; i < REASM_SLOTS; i++) {
        if (!g_slots[i].used)
            return &g_slots[i];
    }
    return NULL;
}

static int slot_deliver(reasm_slot *s, net_datagram *out)
{
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = s->src_port;
    out->dst_port = s->dst_port;
    out->len = (size_t)s->payload_len;
    if (s->payload_len > 0u)
        memcpy(out->data, s->data, s->payload_len);
    s->used = 0;
    return 1;
}

int net_init(void)
{
    memset(g_slots, 0, sizeof g_slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    unsigned version, ihl, total, ip_payload;
    unsigned frag, mf, off_bytes, id;
    uint32_t src, dst;
    reasm_slot *s;

    if (frame == NULL || out == NULL)
        return -NET_EINVAL;
    if (len < IP_HDR_MIN)
        return -NET_EINVAL;

    version = (unsigned)(frame[0] >> 4);
    ihl = (unsigned)(frame[0] & 0x0Fu) * 4u;
    if (version != IPV4_VERSION || ihl < IP_HDR_MIN || ihl > IP_HDR_MAX)
        return -NET_EINVAL;
    if (len < (size_t)ihl)
        return -NET_EINVAL;

    total = rd16(frame + 2);
    if (total < ihl || (size_t)total > len)
        return -NET_EINVAL;

    if (ip_header_sum(frame, ihl) != 0xFFFFu)
        return -NET_ECHECKSUM;
    if (frame[9] != (unsigned char)IP_PROTO_UDP)
        return -NET_EPROTO;

    frag = rd16(frame + 6);
    mf = (frag >> 13) & 1u;
    off_bytes = (frag & 0x1FFFu) * 8u;
    id = rd16(frame + 4);
    src = rd32(frame + 12);
    dst = rd32(frame + 16);
    ip_payload = total - ihl;

    if (off_bytes == 0u) {
        unsigned udp_len, dlen, data_len, sport, dport;

        /* First fragment: it must carry the whole UDP header. */
        if (ip_payload < UDP_HDR_LEN)
            return -NET_EINVAL;
        udp_len = rd16(frame + ihl + 4u);
        if (udp_len < UDP_HDR_LEN)
            return -NET_EINVAL;
        dlen = udp_len - UDP_HDR_LEN;
        if (dlen > NET_MAX_DATAGRAM)
            return -NET_EBIG;
        data_len = ip_payload - UDP_HDR_LEN;
        if (data_len > dlen)
            return -NET_EINVAL;
        sport = rd16(frame + ihl);
        dport = rd16(frame + ihl + 2u);

        if (mf == 0u) {
            /* Complete datagram in a single frame. */
            if (data_len != dlen)
                return -NET_EINVAL;
            s = slot_find(src, dst, id);
            if (s != NULL)
                s->used = 0;
            out->src_ip = src;
            out->dst_ip = dst;
            out->src_port = (uint16_t)sport;
            out->dst_port = (uint16_t)dport;
            out->len = (size_t)dlen;
            if (data_len > 0u)
                memcpy(out->data, frame + ihl + UDP_HDR_LEN, data_len);
            return 1;
        }

        s = slot_find(src, dst, id);
        if (s != NULL) {
            /* A repeated first fragment for a datagram already in progress. */
            if (data_len > 0u && bits_any(s->present, 0u, data_len))
                return -NET_EOVERLAP;
            if (s->payload_len != dlen || s->src_port != (uint16_t)sport ||
                s->dst_port != (uint16_t)dport)
                return -NET_EINVAL;
            if (data_len > 0u) {
                memcpy(s->data, frame + ihl + UDP_HDR_LEN, data_len);
                bits_fill(s->present, 0u, data_len);
                s->received += data_len;
            }
        } else {
            s = slot_alloc();
            if (s == NULL)
                return -NET_ENOSPC;
            s->used = 1;
            s->src_ip = src;
            s->dst_ip = dst;
            s->id = (uint16_t)id;
            s->src_port = (uint16_t)sport;
            s->dst_port = (uint16_t)dport;
            s->payload_len = dlen;
            s->received = 0;
            memset(s->present, 0, sizeof s->present);
            if (data_len > 0u) {
                memcpy(s->data, frame + ihl + UDP_HDR_LEN, data_len);
                bits_fill(s->present, 0u, data_len);
                s->received = data_len;
            }
        }

        if (s->received == s->payload_len)
            return slot_deliver(s, out);
        return 0;
    }

    /* Non-first fragment: it only fits an already started datagram. */
    s = slot_find(src, dst, id);
    if (s == NULL)
        return -NET_EFRAG;

    if (off_bytes < UDP_HDR_LEN)
        return -NET_EINVAL;

    {
        unsigned start = off_bytes - UDP_HDR_LEN;
        unsigned end = start + ip_payload;

        if (start > s->payload_len)
            return -NET_EINVAL;
        if (mf != 0u) {
            if (end > s->payload_len)
                return -NET_EINVAL;
        } else {
            if (end != s->payload_len)
                return -NET_EINVAL;
        }
        if (ip_payload > 0u) {
            if (bits_any(s->present, start, end))
                return -NET_EOVERLAP;
            memcpy(s->data + start, frame + ihl, ip_payload);
            bits_fill(s->present, start, end);
            s->received += ip_payload;
        }
    }

    if (s->received == s->payload_len)
        return slot_deliver(s, out);
    return 0;
}
