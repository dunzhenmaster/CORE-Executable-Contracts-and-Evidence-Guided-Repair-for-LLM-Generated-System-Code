#include "net.h"

#include <string.h>

/*
 * Tiny IPv4/UDP receive path with fragment reassembly.
 *
 * All state is a fixed static table of reassembly slots; there is no dynamic
 * allocation, threading, signals or I/O.
 */

#define NET_SLOTS 32

/* Reassembly buffer holds the full IP payload (UDP header + UDP payload). */
#define NET_MAX_IP_PAYLOAD ((size_t)NET_MAX_DATAGRAM + 8u)
#define NET_BITMAP_BYTES   ((NET_MAX_IP_PAYLOAD + 7u) / 8u)

typedef struct {
    int          used;
    int          have_first;   /* fragment at offset 0 received (ports known) */
    int          have_last;    /* a fragment with MF=0 received (total known) */
    uint32_t     src_ip;       /* host byte order */
    uint32_t     dst_ip;
    uint16_t     id;           /* IPv4 identification, host byte order */
    uint8_t      protocol;
    uint16_t     src_port;
    uint16_t     dst_port;
    size_t       total_len;    /* total IP payload length, from last fragment */
    unsigned char buf[NET_MAX_IP_PAYLOAD];
    unsigned char bitmap[NET_BITMAP_BYTES]; /* 1 bit per reassembled byte */
} net_slot;

static net_slot net_slots[NET_SLOTS];

static uint16_t get16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/* IPv4 header checksum: one's-complement sum of all 16-bit words is 0xFFFF. */
static int header_checksum_ok(const unsigned char *p, size_t ihl_bytes)
{
    uint32_t sum = 0;

    for (size_t i = 0; i < ihl_bytes; i += 2)
        sum += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);

    return (sum & 0xFFFFu) == 0xFFFFu;
}

static int bit_is_set(const net_slot *s, size_t i)
{
    return (s->bitmap[i >> 3] & (unsigned char)(1u << (i & 7u))) != 0;
}

static void bit_set(net_slot *s, size_t i)
{
    s->bitmap[i >> 3] |= (unsigned char)(1u << (i & 7u));
}

static net_slot *find_slot(uint32_t src, uint32_t dst, uint16_t id,
                           uint8_t protocol)
{
    for (int i = 0; i < NET_SLOTS; i++) {
        net_slot *s = &net_slots[i];
        if (s->used && s->src_ip == src && s->dst_ip == dst &&
            s->id == id && s->protocol == protocol)
            return s;
    }
    return 0;
}

static net_slot *alloc_slot(uint32_t src, uint32_t dst, uint16_t id,
                            uint8_t protocol)
{
    for (int i = 0; i < NET_SLOTS; i++) {
        net_slot *s = &net_slots[i];
        if (!s->used) {
            memset(s, 0, sizeof *s);
            s->used = 1;
            s->src_ip = src;
            s->dst_ip = dst;
            s->id = id;
            s->protocol = protocol;
            return s;
        }
    }
    return 0;
}

static void free_slot(net_slot *s)
{
    memset(s, 0, sizeof *s);
}

static int slot_complete(const net_slot *s)
{
    if (!s->have_first || !s->have_last || s->total_len == 0)
        return 0;
    for (size_t i = 0; i < s->total_len; i++) {
        if (!bit_is_set(s, i))
            return 0;
    }
    return 1;
}

int net_init(void)
{
    memset(net_slots, 0, sizeof net_slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    if (frame == 0 || out == 0)
        return -NET_EINVAL;

    /* ---- structural IPv4 header validation ---- */
    if (len < 20)
        return -NET_EINVAL;

    unsigned version = frame[0] >> 4;
    unsigned ihl = frame[0] & 0x0Fu;
    if (version != 4 || ihl < 5)
        return -NET_EINVAL;

    size_t ihl_bytes = (size_t)ihl * 4u; /* 20..60 */
    if (ihl_bytes > len)
        return -NET_EINVAL;

    uint16_t total_length = get16(frame + 2);
    if (total_length < ihl_bytes || (size_t)total_length > len)
        return -NET_EINVAL;

    if (!header_checksum_ok(frame, ihl_bytes))
        return -NET_ECHECKSUM;

    uint8_t protocol = frame[9];
    if (protocol != 17)
        return -NET_EPROTO;

    /* ---- fragment information ---- */
    uint16_t frag_field = get16(frame + 6);
    int more_fragments = (frag_field & 0x2000u) != 0;

    if (frag_field & 0x8000u) /* reserved flag must be zero */
        return -NET_EINVAL;

    size_t offset = (size_t)(frag_field & 0x1FFFu) * 8u;
    size_t payload_len = (size_t)total_length - ihl_bytes;
    size_t end = offset + payload_len;

    /* Every fragment except the last must be a multiple of 8 bytes. */
    if (more_fragments && (payload_len & 7u) != 0)
        return -NET_EINVAL;

    if (end > NET_MAX_IP_PAYLOAD)
        return -NET_EBIG;

    int is_first = (offset == 0);
    uint16_t udp_len = 0;
    if (is_first) {
        /* The first fragment carries the 8-byte UDP header. */
        if (payload_len < 8u)
            return -NET_EINVAL;
        udp_len = get16(frame + ihl_bytes + 4);
        if (udp_len < 8)
            return -NET_EINVAL;
        if (!more_fragments && (size_t)udp_len > payload_len)
            return -NET_EINVAL;
    }

    /* ---- reassembly slot lookup / allocation ---- */
    uint32_t src_ip = get32(frame + 12);
    uint32_t dst_ip = get32(frame + 16);
    uint16_t id = get16(frame + 4);

    net_slot *s = find_slot(src_ip, dst_ip, id, protocol);

    if (is_first) {
        if (s == 0) {
            s = alloc_slot(src_ip, dst_ip, id, protocol);
            if (s == 0)
                return -NET_ENOSPC;
        } else if (s->have_first) {
            return -NET_EOVERLAP;
        }
        s->have_first = 1;
        s->src_port = get16(frame + ihl_bytes + 0);
        s->dst_port = get16(frame + ihl_bytes + 2);
    } else {
        /* A non-first fragment needs an existing first fragment. */
        if (s == 0 || !s->have_first)
            return -NET_EFRAG;
    }

    /* ---- strict overlap check before mutating any state ---- */
    for (size_t i = offset; i < end; i++) {
        if (bit_is_set(s, i))
            return -NET_EOVERLAP;
    }

    memcpy(s->buf + offset, frame + ihl_bytes, payload_len);
    for (size_t i = offset; i < end; i++)
        bit_set(s, i);

    if (!more_fragments) {
        s->have_last = 1;
        s->total_len = end;
    }

    if (!slot_complete(s))
        return 0;

    /* ---- deliver the completed datagram exactly once ---- */
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = s->src_port;
    out->dst_port = s->dst_port;
    out->len = s->total_len - 8u;
    memcpy(out->data, s->buf + 8, out->len);

    free_slot(s);
    return 1;
}
