#include "net.h"

#include <string.h>

/*
 * Tiny IPv4/UDP receive path.
 *
 * All reassembly state lives in a fixed table of slots keyed by
 * (source address, destination address, IP identification).  Only a
 * first fragment (offset 0) creates a slot; later fragments must match
 * an existing slot or they are dropped with -NET_EFRAG.
 */

#define NET_SLOTS      8
#define NET_UDP_HDR    8
#define NET_MAX_UDP    (NET_MAX_DATAGRAM + NET_UDP_HDR)
#define NET_HAVE_BYTES ((NET_MAX_UDP + 7) / 8)

typedef struct {
    int             used;
    uint32_t        src_ip;
    uint32_t        dst_ip;
    uint16_t        id;
    uint16_t        total;      /* UDP header + payload, 8..NET_MAX_UDP */
    uint16_t        src_port;
    uint16_t        dst_port;
    uint32_t        got;        /* number of distinct bytes received */
    unsigned char   have[NET_HAVE_BYTES];
    unsigned char   data[NET_MAX_UDP];
} net_slot;

static net_slot slot_table[NET_SLOTS];

static uint16_t read_be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int header_checksum_ok(const unsigned char *hdr, size_t ihl)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i + 1 < ihl; i += 2) {
        sum += ((uint32_t)hdr[i] << 8) | (uint32_t)hdr[i + 1];
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return sum == 0xFFFFu;
}

static net_slot *slot_find(uint32_t src_ip, uint32_t dst_ip, uint16_t id)
{
    size_t i;

    for (i = 0; i < NET_SLOTS; i++) {
        net_slot *s = &slot_table[i];
        if (s->used && s->id == id && s->src_ip == src_ip &&
            s->dst_ip == dst_ip) {
            return s;
        }
    }
    return NULL;
}

static net_slot *slot_alloc(uint32_t src_ip, uint32_t dst_ip, uint16_t id,
                            uint16_t total, uint16_t src_port,
                            uint16_t dst_port)
{
    size_t i;

    for (i = 0; i < NET_SLOTS; i++) {
        net_slot *s = &slot_table[i];
        if (!s->used) {
            memset(s, 0, sizeof *s);
            s->used = 1;
            s->src_ip = src_ip;
            s->dst_ip = dst_ip;
            s->id = id;
            s->total = total;
            s->src_port = src_port;
            s->dst_port = dst_port;
            return s;
        }
    }
    return NULL;
}

static int slot_overlaps(const net_slot *s, size_t off, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        size_t byte = off + i;
        if (s->have[byte >> 3] & (unsigned char)(1u << (byte & 7u))) {
            return 1;
        }
    }
    return 0;
}

static void slot_store(net_slot *s, size_t off, const unsigned char *src,
                       size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        size_t byte = off + i;
        s->have[byte >> 3] |= (unsigned char)(1u << (byte & 7u));
        s->data[byte] = src[i];
    }
    s->got += (uint32_t)n;
}

/* Deliver and free the slot if every byte of the datagram is present. */
static int slot_finish(net_slot *s, net_datagram *out)
{
    if (s->got < (uint32_t)s->total) {
        return 0;
    }
    if (out == NULL) {
        s->used = 0;
        return -NET_EINVAL;
    }
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = s->src_port;
    out->dst_port = s->dst_port;
    out->len = (size_t)s->total - NET_UDP_HDR;
    memcpy(out->data, s->data + NET_UDP_HDR, out->len);
    s->used = 0;
    return 1;
}

int net_init(void)
{
    memset(slot_table, 0, sizeof slot_table);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    size_t ihl;
    size_t ip_payload;
    size_t off;
    size_t end;
    uint16_t total;
    uint16_t flags;
    uint16_t id;
    uint16_t udp_len;
    uint32_t src_ip;
    uint32_t dst_ip;
    int mf;
    int df;
    net_slot *s;

    if (frame == NULL) {
        return -NET_EINVAL;
    }
    if (len < 20) {
        return -NET_EINVAL;
    }
    if ((frame[0] >> 4) != 4) {
        return -NET_EINVAL;
    }

    ihl = (size_t)(frame[0] & 0x0Fu) * 4u;
    if (ihl < 20 || ihl > 60 || len < ihl) {
        return -NET_EINVAL;
    }

    total = read_be16(frame + 2);
    if ((size_t)total < ihl || (size_t)total > len) {
        return -NET_EINVAL;
    }

    if (!header_checksum_ok(frame, ihl)) {
        return -NET_ECHECKSUM;
    }

    if (frame[9] != 17u) {
        return -NET_EPROTO;
    }

    ip_payload = (size_t)total - ihl;
    if (ip_payload == 0) {
        return -NET_EINVAL;
    }

    flags = read_be16(frame + 6);
    mf = (flags & 0x2000u) != 0;
    df = (flags & 0x4000u) != 0;
    off = (size_t)(flags & 0x1FFFu) * 8u;
    if (df && (mf || off != 0)) {
        return -NET_EINVAL;     /* don't-fragment contradicts fragmentation */
    }
    if (mf && (ip_payload % 8u) != 0) {
        return -NET_EINVAL;     /* non-last fragment must be 8-byte aligned */
    }

    id = read_be16(frame + 4);
    src_ip = read_be32(frame + 12);
    dst_ip = read_be32(frame + 16);

    if (off == 0) {
        uint16_t src_port;
        uint16_t dst_port;

        if (ip_payload < NET_UDP_HDR) {
            return -NET_EINVAL;
        }
        udp_len = read_be16(frame + ihl + 4);
        if (udp_len < NET_UDP_HDR) {
            return -NET_EINVAL;
        }
        if ((size_t)udp_len > NET_MAX_UDP) {
            return -NET_EBIG;
        }

        src_port = read_be16(frame + ihl);
        dst_port = read_be16(frame + ihl + 2);

        if (!mf) {
            /* Complete, unfragmented datagram. */
            if ((size_t)udp_len > ip_payload) {
                return -NET_EINVAL;
            }
            if (out == NULL) {
                return -NET_EINVAL;
            }
            out->src_ip = src_ip;
            out->dst_ip = dst_ip;
            out->src_port = src_port;
            out->dst_port = dst_port;
            out->len = (size_t)udp_len - NET_UDP_HDR;
            memcpy(out->data, frame + ihl + NET_UDP_HDR, out->len);
            return 1;
        }

        /* First fragment: the UDP length states the whole datagram size. */
        if ((size_t)udp_len < ip_payload) {
            return -NET_EINVAL;
        }

        s = slot_find(src_ip, dst_ip, id);
        if (s != NULL) {
            if (s->total != udp_len) {
                return -NET_EINVAL;
            }
        } else {
            s = slot_alloc(src_ip, dst_ip, id, udp_len, src_port, dst_port);
            if (s == NULL) {
                return -NET_ENOSPC;
            }
        }

        if (slot_overlaps(s, 0, ip_payload)) {
            s->used = 0;            /* overlapping fragment: drop datagram */
            return -NET_EOVERLAP;
        }
        slot_store(s, 0, frame + ihl, ip_payload);
        return slot_finish(s, out);
    }

    /* Non-first fragment. */
    s = slot_find(src_ip, dst_ip, id);
    if (s == NULL) {
        return -NET_EFRAG;
    }

    end = off + ip_payload;
    if (end > (size_t)s->total) {
        return -NET_EINVAL;
    }
    if (!mf && end != (size_t)s->total) {
        return -NET_EINVAL;     /* last fragment must reach the datagram end */
    }
    if (slot_overlaps(s, off, ip_payload)) {
        s->used = 0;                /* overlapping fragment: drop datagram */
        return -NET_EOVERLAP;
    }
    slot_store(s, off, frame + ihl, ip_payload);
    return slot_finish(s, out);
}
