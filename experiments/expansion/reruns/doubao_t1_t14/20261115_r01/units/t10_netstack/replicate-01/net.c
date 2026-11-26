#include "net.h"

#include <string.h>

/*
 * Fixed-size IPv4/UDP fragment reassembly table.
 *
 * A reassembly slot holds the whole IP payload of one datagram, i.e. the
 * 8-byte UDP header followed by at most NET_MAX_DATAGRAM payload bytes.
 * A per-byte bitmap records which positions have already been received,
 * which makes overlap detection and completeness checks exact regardless
 * of the order fragments arrive in.
 */

#define NET_SLOTS        16
#define REASM_CAP        (NET_MAX_DATAGRAM + 8u) /* UDP header + payload */
#define BITMAP_BYTES     ((REASM_CAP + 7u) / 8u)

typedef struct {
    int           used;
    uint32_t      src_ip;
    uint32_t      dst_ip;
    uint16_t      id;
    uint16_t      udp_len;   /* full UDP length (header + payload), host order */
    int           have_udp;  /* first fragment (offset 0) was received */
    size_t        total;     /* 0 until the MF=0 fragment defines the end */
    size_t        received;  /* bytes stored so far (no overlaps allowed) */
    unsigned char buf[REASM_CAP];
    unsigned char seen[BITMAP_BYTES];
} net_slot;

static net_slot g_table[NET_SLOTS];

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static int range_overlaps(const net_slot *s, size_t start, size_t end)
{
    for (size_t i = start; i < end; i++) {
        if (s->seen[i >> 3] & (unsigned char)(1u << (i & 7u)))
            return 1;
    }
    return 0;
}

static int range_any_set_after(const net_slot *s, size_t pos)
{
    for (size_t i = pos; i < REASM_CAP; i++) {
        if (s->seen[i >> 3] & (unsigned char)(1u << (i & 7u)))
            return 1;
    }
    return 0;
}

static int all_bytes_seen(const net_slot *s, size_t total)
{
    for (size_t i = 0; i < total; i++) {
        if (!(s->seen[i >> 3] & (unsigned char)(1u << (i & 7u))))
            return 0;
    }
    return 1;
}

int net_init(void)
{
    memset(g_table, 0, sizeof g_table);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    if (frame == NULL || out == NULL)
        return -NET_EINVAL;

    /* ---- Fixed IPv4 header ------------------------------------------------ */
    if (len < 20u)
        return -NET_EINVAL;

    unsigned ver_ihl = frame[0];
    if ((ver_ihl >> 4) != 4u)
        return -NET_EINVAL;

    unsigned ihl_words = ver_ihl & 0x0Fu;
    if (ihl_words < 5u)
        return -NET_EINVAL;

    size_t ihl = (size_t)ihl_words * 4u;
    if (ihl > len)
        return -NET_EINVAL;

    uint16_t total_len = rd16(frame + 2);
    if ((size_t)total_len < ihl || (size_t)total_len > len)
        return -NET_EINVAL;

    /* Header checksum: sum of all 16-bit header words must fold to 0xFFFF. */
    uint32_t sum = 0;
    for (size_t i = 0; i < ihl; i += 2u)
        sum += (uint32_t)(((unsigned)frame[i] << 8) | frame[i + 1]);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    if ((sum & 0xFFFFu) != 0xFFFFu)
        return -NET_ECHECKSUM;

    if (frame[9] != 17u)
        return -NET_EPROTO;

    /* ---- Fragmentation fields --------------------------------------------- */
    uint16_t ident = rd16(frame + 4);
    uint16_t frag  = rd16(frame + 6);

    if (frag & 0x8000u)          /* reserved bit must be zero */
        return -NET_EINVAL;

    int more_frags = (frag & 0x2000u) != 0;
    size_t start   = (size_t)(frag & 0x1FFFu) * 8u;
    size_t pay_len = (size_t)total_len - ihl;
    size_t end     = start + pay_len;

    if (pay_len == 0u)
        return -NET_EINVAL;
    /* Every fragment except the last must end on an 8-byte boundary. */
    if (more_frags && (pay_len & 7u) != 0u)
        return -NET_EINVAL;
    if (end > REASM_CAP)
        return -NET_EBIG;

    /* The first fragment carries the 8-byte UDP header; validate it up
     * front, before any reassembly state is touched. */
    uint16_t udp_len = 0;
    if (start == 0u) {
        if (pay_len < 8u)
            return -NET_EINVAL;
        udp_len = rd16(frame + ihl + 4);
        if (udp_len < 8u)
            return -NET_EINVAL;
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM)
            return -NET_EBIG;
    }

    /* ---- Locate or create the reassembly slot ----------------------------- */
    uint32_t src_ip = rd32(frame + 12);
    uint32_t dst_ip = rd32(frame + 16);

    net_slot *s = NULL;
    for (unsigned i = 0; i < NET_SLOTS; i++) {
        net_slot *c = &g_table[i];
        if (c->used && c->src_ip == src_ip && c->dst_ip == dst_ip &&
            c->id == ident) {
            s = c;
            break;
        }
    }

    if (s == NULL) {
        if (start != 0u)
            return -NET_EFRAG;
        for (unsigned i = 0; i < NET_SLOTS; i++) {
            if (!g_table[i].used) {
                s = &g_table[i];
                break;
            }
        }
        if (s == NULL)
            return -NET_ENOSPC;

        memset(s, 0, sizeof *s);
        s->used   = 1;
        s->src_ip = src_ip;
        s->dst_ip = dst_ip;
        s->id     = ident;
    }

    /* ---- Overlap and bounds checks ---------------------------------------- */
    if (range_overlaps(s, start, end))
        return -NET_EOVERLAP;
    if (s->total != 0u && end > s->total)
        return -NET_EINVAL;

    /* ---- Store the fragment ------------------------------------------------ */
    memcpy(s->buf + start, frame + ihl, pay_len);
    for (size_t i = start; i < end; i++)
        s->seen[i >> 3] |= (unsigned char)(1u << (i & 7u));
    s->received += pay_len;

    if (start == 0u) {
        s->udp_len  = udp_len;
        s->have_udp = 1;
    }

    if (!more_frags) {
        if (s->total != 0u && s->total != end)
            return -NET_EINVAL;
        /* Bytes must not already have been stored past the declared end. */
        if (range_any_set_after(s, end))
            return -NET_EINVAL;
        s->total = end;
    }

    if (s->total == 0u || !all_bytes_seen(s, s->total))
        return 0;

    /* ---- Complete: validate and deliver ----------------------------------- */
    if (!s->have_udp || s->total != (size_t)s->udp_len)
        return -NET_EINVAL;

    out->src_ip   = s->src_ip;
    out->dst_ip   = s->dst_ip;
    out->src_port = rd16(s->buf);
    out->dst_port = rd16(s->buf + 2);
    out->len      = (size_t)s->udp_len - 8u;
    memcpy(out->data, s->buf + 8, out->len);

    memset(s, 0, sizeof *s);
    return 1;
}
