#include "net.h"

#include <string.h>

/*
 * Fixed-size fragment reassembly table.  No dynamic allocation, no threads,
 * no I/O: everything lives in the static array below.
 */

#define REASM_SLOTS        8
#define UDP_HDR_LEN        8u
#define IP_MIN_HDR         20u
#define IP_MAX_HDR         60u
#define IP_MAX_IP_PAYLOAD  (NET_MAX_DATAGRAM + UDP_HDR_LEN) /* UDP header + payload */
#define UDP_PROTO          17u

typedef struct {
    int used;
    uint32_t src_ip;   /* host byte order */
    uint32_t dst_ip;   /* host byte order */
    uint16_t id;       /* host byte order */
    size_t total;      /* reassembled IP payload length (UDP header + data) */
    int last_seen;     /* a fragment with MF == 0 and a consistent end arrived */
    unsigned char have[IP_MAX_IP_PAYLOAD];
    unsigned char data[IP_MAX_IP_PAYLOAD];
} reasm_slot;

static reasm_slot g_slots[REASM_SLOTS];

static uint16_t read16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int checksum_ok(const unsigned char *hdr, size_t ihl)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i + 1 < ihl; i += 2)
        sum += ((uint32_t)hdr[i] << 8) | (uint32_t)hdr[i + 1];
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return sum == 0xFFFFu;
}

static reasm_slot *slot_find(uint32_t src, uint32_t dst, uint16_t id)
{
    int i;

    for (i = 0; i < REASM_SLOTS; i++) {
        if (g_slots[i].used && g_slots[i].src_ip == src &&
            g_slots[i].dst_ip == dst && g_slots[i].id == id)
            return &g_slots[i];
    }
    return NULL;
}

static reasm_slot *slot_alloc(uint32_t src, uint32_t dst, uint16_t id,
                              size_t total)
{
    int i;

    for (i = 0; i < REASM_SLOTS; i++) {
        if (!g_slots[i].used) {
            memset(&g_slots[i], 0, sizeof g_slots[i]);
            g_slots[i].used = 1;
            g_slots[i].src_ip = src;
            g_slots[i].dst_ip = dst;
            g_slots[i].id = id;
            g_slots[i].total = total;
            g_slots[i].last_seen = 0;
            return &g_slots[i];
        }
    }
    return NULL;
}

/* Copy fragment bytes into the slot.  Fails without changing anything if the
 * range touches a byte that was already received. */
static int slot_insert(reasm_slot *s, size_t off, const unsigned char *data,
                       size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (s->have[off + i])
            return -1;
    }
    for (i = 0; i < n; i++) {
        s->data[off + i] = data[i];
        s->have[off + i] = 1;
    }
    return 0;
}

static int slot_complete(const reasm_slot *s)
{
    size_t i;

    for (i = 0; i < s->total; i++) {
        if (!s->have[i])
            return 0;
    }
    return 1;
}

static void slot_free(reasm_slot *s)
{
    s->used = 0;
}

static void slot_deliver(const reasm_slot *s, net_datagram *out)
{
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = read16(s->data);
    out->dst_port = read16(s->data + 2);
    out->len = s->total - UDP_HDR_LEN;
    memcpy(out->data, s->data + UDP_HDR_LEN, out->len);
}

int net_init(void)
{
    memset(g_slots, 0, sizeof g_slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    size_t ihl;
    size_t ip_payload;
    size_t offset;
    size_t udp_len;
    uint16_t total_len;
    uint16_t frag_field;
    uint32_t src;
    uint32_t dst;
    uint16_t id;
    int mf;
    int df;
    const unsigned char *payload;
    reasm_slot *s;

    if (frame == NULL || out == NULL)
        return -NET_EINVAL;
    if (len < (size_t)IP_MIN_HDR)
        return -NET_EINVAL;

    /* Version must be IPv4. */
    if ((frame[0] >> 4) != 4u)
        return -NET_EINVAL;

    ihl = (size_t)(frame[0] & 0x0Fu) * 4u;
    if (ihl < (size_t)IP_MIN_HDR || ihl > (size_t)IP_MAX_HDR || ihl > len)
        return -NET_EINVAL;

    if (!checksum_ok(frame, ihl))
        return -NET_ECHECKSUM;

    total_len = read16(frame + 2);
    if ((size_t)total_len < ihl || (size_t)total_len > len)
        return -NET_EINVAL;
    if (frame[9] != (unsigned char)UDP_PROTO)
        return -NET_EPROTO;

    frag_field = read16(frame + 6);
    if (frag_field & 0x8000u)          /* reserved flag must be zero */
        return -NET_EINVAL;
    df = (frag_field & 0x4000u) != 0;
    mf = (frag_field & 0x2000u) != 0;
    offset = (size_t)(frag_field & 0x1FFFu) * 8u;
    if (df && (mf || offset != 0))
        return -NET_EINVAL;

    ip_payload = (size_t)total_len - ihl;
    payload = frame + ihl;

    /* Every non-final fragment must carry a multiple of 8 data bytes. */
    if (mf && (ip_payload % 8u) != 0)
        return -NET_EINVAL;

    src = read32(frame + 12);
    dst = read32(frame + 16);
    id = read16(frame + 4);

    /* Unfragmented datagram: parse and deliver directly. */
    if (offset == 0 && !mf) {
        if (ip_payload < (size_t)UDP_HDR_LEN)
            return -NET_EINVAL;
        udp_len = (size_t)read16(payload + 4);
        if (udp_len < (size_t)UDP_HDR_LEN)
            return -NET_EINVAL;
        if (udp_len - (size_t)UDP_HDR_LEN > (size_t)NET_MAX_DATAGRAM)
            return -NET_EBIG;
        if (udp_len > ip_payload)
            return -NET_EINVAL;

        out->src_ip = src;
        out->dst_ip = dst;
        out->src_port = read16(payload);
        out->dst_port = read16(payload + 2);
        out->len = udp_len - (size_t)UDP_HDR_LEN;
        memcpy(out->data, payload + UDP_HDR_LEN, out->len);
        return 1;
    }

    /* Fragment that carries the UDP header (first fragment). */
    if (offset == 0) {
        if (ip_payload < (size_t)UDP_HDR_LEN)
            return -NET_EINVAL;
        udp_len = (size_t)read16(payload + 4);
        if (udp_len < (size_t)UDP_HDR_LEN)
            return -NET_EINVAL;
        if (udp_len - (size_t)UDP_HDR_LEN > (size_t)NET_MAX_DATAGRAM)
            return -NET_EBIG;
        if (ip_payload > udp_len)
            return -NET_EINVAL;

        s = slot_find(src, dst, id);
        if (s == NULL) {
            s = slot_alloc(src, dst, id, udp_len);
            if (s == NULL)
                return -NET_ENOSPC;
        }
    } else {
        /* "More fragments" pieces need an already established first fragment. */
        s = slot_find(src, dst, id);
        if (s == NULL)
            return -NET_EFRAG;
        if (offset + ip_payload > s->total)
            return -NET_EINVAL;
    }

    /* The final fragment must end exactly at the datagram length. */
    if (!mf && offset + ip_payload != s->total)
        return -NET_EINVAL;

    if (slot_insert(s, offset, payload, ip_payload) != 0)
        return -NET_EOVERLAP;

    if (!mf)
        s->last_seen = 1;

    if (s->last_seen && slot_complete(s)) {
        slot_deliver(s, out);
        slot_free(s);
        return 1;
    }
    return 0;
}
