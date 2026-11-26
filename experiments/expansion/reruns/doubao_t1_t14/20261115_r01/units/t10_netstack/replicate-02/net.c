#include "net.h"

#include <string.h>

/*
 * Tiny IPv4/UDP receive path with fixed-table fragment reassembly.
 * No allocation, threads, signals, atomics or I/O: all state is static.
 */

/* IP payload space holds the 8-byte UDP header plus up to NET_MAX_DATAGRAM. */
#define NET_PAYLOAD_MAX   ((size_t)NET_MAX_DATAGRAM + 8u)
#define NET_SLOTS         8
#define NET_BITMAP_BYTES  ((NET_PAYLOAD_MAX + 7u) / 8u)

typedef struct {
    int used;
    int got_last;                 /* a fragment with MF=0 was received */
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    uint8_t protocol;
    size_t total;                 /* total IP payload bytes, once got_last */
    unsigned char buf[NET_PAYLOAD_MAX];
    unsigned char bitmap[NET_BITMAP_BYTES]; /* one bit per byte of buf */
} net_slot;

static net_slot g_slots[NET_SLOTS];

int net_init(void)
{
    memset(g_slots, 0, sizeof g_slots);
    return 0;
}

static uint16_t get16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* IPv4 header checksum: one's-complement sum of every 16-bit word. */
static int header_checksum_ok(const unsigned char *p, size_t ihl)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < ihl; i += 2)
        sum += (uint32_t)((((uint32_t)p[i]) << 8) | p[i + 1]);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (sum & 0xFFFFu) == 0xFFFFu;
}

static int bit_get(const unsigned char *bitmap, size_t i)
{
    return (bitmap[i >> 3] >> (7 - (i & 7u))) & 1;
}

static void bit_set(unsigned char *bitmap, size_t i)
{
    bitmap[i >> 3] |= (unsigned char)(1u << (7 - (i & 7u)));
}

static net_slot *slot_find(uint32_t src, uint32_t dst, uint8_t proto,
                           uint16_t id)
{
    size_t i;

    for (i = 0; i < NET_SLOTS; i++) {
        net_slot *s = &g_slots[i];
        if (s->used && s->src_ip == src && s->dst_ip == dst &&
            s->protocol == proto && s->id == id)
            return s;
    }
    return NULL;
}

static net_slot *slot_alloc(void)
{
    size_t i;

    for (i = 0; i < NET_SLOTS; i++) {
        if (!g_slots[i].used) {
            memset(&g_slots[i], 0, sizeof g_slots[i]);
            g_slots[i].used = 1;
            return &g_slots[i];
        }
    }
    return NULL;
}

static int deliver(net_datagram *out, const net_slot *s)
{
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = get16(s->buf);
    out->dst_port = get16(s->buf + 2);
    out->len = s->total - 8u; /* skip the UDP header */
    memcpy(out->data, s->buf + 8, out->len);
    return 1;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    unsigned version;
    unsigned ihl_words;
    size_t ihl;
    uint16_t total_len;
    uint8_t protocol;
    uint16_t frag_field;
    int more_frags;
    size_t offset;
    size_t frag_bytes;
    size_t end;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    net_slot *s;
    size_t i;

    if (frame == NULL || len < 20u)
        return -NET_EINVAL;

    version = frame[0] >> 4;
    ihl_words = frame[0] & 0x0Fu;
    if (version != 4u || ihl_words < 5u)
        return -NET_EINVAL;
    ihl = (size_t)ihl_words * 4u; /* 20..60 bytes */
    if (ihl > len)
        return -NET_EINVAL;

    total_len = get16(frame + 2);
    if (total_len < ihl || (size_t)total_len > len)
        return -NET_EINVAL;

    if (!header_checksum_ok(frame, ihl))
        return -NET_ECHECKSUM;

    protocol = frame[9];
    if (protocol != 17u)
        return -NET_EPROTO;

    frag_field = get16(frame + 6);
    if (frag_field & 0x8000u) /* reserved flag must be zero */
        return -NET_EINVAL;
    more_frags = (frag_field & 0x2000u) != 0;
    offset = (size_t)(frag_field & 0x1FFFu) * 8u;
    frag_bytes = (size_t)total_len - ihl;
    end = offset + frag_bytes;

    if (end > NET_PAYLOAD_MAX)
        return -NET_EBIG;

    src_ip = get32(frame + 12);
    dst_ip = get32(frame + 16);
    id = get16(frame + 4);

    /* Unfragmented datagram: parse and deliver directly, no slot needed. */
    if (offset == 0u && !more_frags) {
        const unsigned char *udp;
        uint16_t udp_len;

        if (frag_bytes < 8u)
            return -NET_EINVAL;
        udp = frame + ihl;
        udp_len = get16(udp + 4);
        if (udp_len < 8u || (size_t)udp_len > frag_bytes)
            return -NET_EINVAL;
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM)
            return -NET_EBIG;

        out->src_ip = src_ip;
        out->dst_ip = dst_ip;
        out->src_port = get16(udp);
        out->dst_port = get16(udp + 2);
        out->len = (size_t)udp_len - 8u;
        memcpy(out->data, udp + 8, out->len);
        return 1;
    }

    /* Fragmented traffic reassembles in a slot keyed by the IP 4-tuple. */
    s = slot_find(src_ip, dst_ip, protocol, id);

    if (offset == 0u) {
        uint16_t udp_len;

        if (frag_bytes < 8u)
            return -NET_EINVAL;
        udp_len = get16(frame + ihl + 4);
        if (udp_len < 8u)
            return -NET_EINVAL;
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM)
            return -NET_EBIG;
        if (s != NULL)
            return -NET_EOVERLAP; /* byte 0 of this datagram already seen */
        s = slot_alloc();
        if (s == NULL)
            return -NET_ENOSPC;
        s->src_ip = src_ip;
        s->dst_ip = dst_ip;
        s->id = id;
        s->protocol = protocol;
    } else {
        if (s == NULL)
            return -NET_EFRAG;
    }

    /* Strict overlap policy: any already-received byte drops the fragment. */
    for (i = offset; i < end; i++) {
        if (bit_get(s->bitmap, i))
            return -NET_EOVERLAP;
    }

    memcpy(s->buf + offset, frame + ihl, frag_bytes);
    for (i = offset; i < end; i++)
        bit_set(s->bitmap, i);

    if (!more_frags) {
        s->got_last = 1;
        s->total = end;
    }

    if (s->got_last) {
        for (i = 0; i < s->total; i++) {
            if (!bit_get(s->bitmap, i))
                return 0; /* still missing bytes */
        }
        {
            int rc = deliver(out, s);
            s->used = 0; /* free the slot on delivery */
            return rc;
        }
    }

    return 0;
}
