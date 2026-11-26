#include "net.h"

#include <string.h>

/*
 * Fixed-size IPv4/UDP fragment reassembly table.
 *
 * A reassembly slot stores the whole IP payload (8-byte UDP header plus up to
 * NET_MAX_DATAGRAM payload bytes) and a bitmap marking the bytes already
 * received.  Slots are keyed by (src ip, dst ip, ip id); the protocol is
 * always UDP because non-UDP frames are rejected earlier.
 */

#define NET_PAYLOAD_CAP (NET_MAX_DATAGRAM + 8u)          /* UDP hdr + payload */
#define NET_MAP_SIZE    ((NET_PAYLOAD_CAP + 7u) / 8u)
#define NET_SLOTS       8

typedef struct {
    int used;
    int have_last;                 /* a fragment with MF=0 was received */
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t udp_len;              /* UDP length declared by fragment 0 */
    size_t total;                  /* full IP payload length, once known */
    size_t received;               /* number of bytes stored so far */
    unsigned char buf[NET_PAYLOAD_CAP];
    unsigned char map[NET_MAP_SIZE];
} net_slot;

static net_slot slots[NET_SLOTS];

static uint16_t get16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/* IPv4 header checksum: the one's-complement sum of every header word is
 * 0xffff when the stored checksum is correct. */
static int header_checksum_ok(const unsigned char *p, size_t ihl)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < ihl; i += 2)
        sum += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (sum & 0xFFFFu) == 0xFFFFu;
}

static int map_test(const net_slot *s, size_t i)
{
    return (s->map[i >> 3] >> (i & 7u)) & 1u;
}

static void map_set(net_slot *s, size_t i)
{
    s->map[i >> 3] |= (unsigned char)(1u << (i & 7u));
}

static int slot_matches(const net_slot *s, uint32_t src, uint32_t dst, uint16_t id)
{
    return s->used && s->src_ip == src && s->dst_ip == dst && s->id == id;
}

static int deliver(int s, net_datagram *out)
{
    out->src_ip   = slots[s].src_ip;
    out->dst_ip   = slots[s].dst_ip;
    out->src_port = slots[s].src_port;
    out->dst_port = slots[s].dst_port;
    out->len      = slots[s].total - 8u;
    memcpy(out->data, slots[s].buf + 8, out->len);
    slots[s].used = 0;
    return 1;
}

int net_init(void)
{
    memset(slots, 0, sizeof(slots));
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    if (frame == NULL || out == NULL || len < 20u)
        return -NET_EINVAL;

    unsigned ver = frame[0] >> 4;
    unsigned ihl_words = frame[0] & 0x0Fu;
    if (ver != 4u || ihl_words < 5u)
        return -NET_EINVAL;

    size_t ihl = (size_t)ihl_words * 4u;
    if (ihl > len)
        return -NET_EINVAL;

    uint16_t total = get16(frame + 2);
    if ((size_t)total < ihl || (size_t)total > len)
        return -NET_EINVAL;

    if (!header_checksum_ok(frame, ihl))
        return -NET_ECHECKSUM;

    if (frame[9] != 17u)            /* protocol must be UDP */
        return -NET_EPROTO;

    uint16_t frag = get16(frame + 6);
    if (frag & 0x8000u)             /* reserved flag must be zero */
        return -NET_EINVAL;

    int mf = (frag & 0x2000u) != 0;
    size_t start = (size_t)(frag & 0x1FFFu) * 8u;
    size_t ip_pl = (size_t)total - ihl;
    if (ip_pl == 0u)
        return -NET_EINVAL;

    size_t end = start + ip_pl;
    if (end < start || end > NET_PAYLOAD_CAP)
        return -NET_EBIG;

    uint32_t src = get32(frame + 12);
    uint32_t dst = get32(frame + 16);
    uint16_t id  = get16(frame + 4);

    if (start == 0u) {
        /* First fragment: it carries the 8-byte UDP header. */
        if (ip_pl < 8u)
            return -NET_EINVAL;

        const unsigned char *udp = frame + ihl;
        uint16_t sport   = get16(udp);
        uint16_t dport   = get16(udp + 2);
        uint16_t udp_len = get16(udp + 4);

        if (udp_len < 8u)
            return -NET_EINVAL;
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM)
            return -NET_EBIG;
        if (!mf && (size_t)udp_len != ip_pl)
            return -NET_EINVAL;

        int s = -1;
        for (int i = 0; i < NET_SLOTS; i++) {
            if (slot_matches(&slots[i], src, dst, id)) {
                /* A retransmitted first fragment overlaps bytes already
                 * stored; reject it without disturbing the slot. */
                return -NET_EOVERLAP;
            }
        }
        for (int i = 0; i < NET_SLOTS; i++) {
            if (!slots[i].used) {
                s = i;
                break;
            }
        }
        if (s < 0)
            return -NET_ENOSPC;

        memset(&slots[s], 0, sizeof(slots[s]));
        slots[s].used     = 1;
        slots[s].src_ip   = src;
        slots[s].dst_ip   = dst;
        slots[s].id       = id;
        slots[s].src_port = sport;
        slots[s].dst_port = dport;
        slots[s].udp_len  = udp_len;

        for (size_t i = 0; i < ip_pl; i++) {
            slots[s].buf[i] = udp[i];
            map_set(&slots[s], i);
        }
        slots[s].received = ip_pl;

        if (!mf) {
            slots[s].have_last = 1;
            slots[s].total     = ip_pl;
            return deliver(s, out);
        }
        return 0;
    }

    /* Subsequent fragment: a matching first fragment must exist. */
    int s = -1;
    for (int i = 0; i < NET_SLOTS; i++) {
        if (slot_matches(&slots[i], src, dst, id)) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -NET_EFRAG;

    if (end > (size_t)slots[s].udp_len)
        return -NET_EINVAL;
    if (!mf) {
        if (slots[s].have_last || end != (size_t)slots[s].udp_len)
            return -NET_EINVAL;
    }

    /* Reject the whole fragment before touching any state on overlap. */
    for (size_t i = start; i < end; i++) {
        if (map_test(&slots[s], i))
            return -NET_EOVERLAP;
    }

    const unsigned char *payload = frame + ihl;
    for (size_t i = 0; i < ip_pl; i++) {
        slots[s].buf[start + i] = payload[i];
        map_set(&slots[s], start + i);
    }
    slots[s].received += ip_pl;

    if (!mf) {
        slots[s].have_last = 1;
        slots[s].total     = end;
    }

    if (slots[s].have_last && slots[s].received == slots[s].total)
        return deliver(s, out);
    return 0;
}
