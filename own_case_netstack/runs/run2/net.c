#include "net.h"

#include <string.h>

/*
 * Largest reassembled IP payload: the 8-byte UDP header plus at most
 * NET_MAX_DATAGRAM bytes of UDP payload.
 */
#define NET_MAX_IP_PAYLOAD ((size_t)NET_MAX_DATAGRAM + 8u)

/* Number of datagrams that may be reassembled concurrently. */
#define NET_REASM_SLOTS 8u

typedef struct {
    int used;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    uint16_t total;   /* expected IP payload bytes, UDP header included */
    uint16_t src_port;
    uint16_t dst_port;
    size_t received;  /* bytes received so far */
    unsigned char data[NET_MAX_IP_PAYLOAD];
    unsigned char have[NET_MAX_IP_PAYLOAD];
} net_reasm_slot;

static net_reasm_slot net_slots[NET_REASM_SLOTS];

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int header_checksum_ok(const unsigned char *p, size_t n)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i + 1 < n; i += 2) {
        sum += ((uint32_t)p[i] << 8) | (uint32_t)p[i + 1];
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return sum == 0xFFFFu;
}

static net_reasm_slot *slot_find(uint32_t src, uint32_t dst, uint16_t id)
{
    size_t i;

    for (i = 0; i < NET_REASM_SLOTS; i++) {
        if (net_slots[i].used && net_slots[i].src_ip == src &&
            net_slots[i].dst_ip == dst && net_slots[i].id == id) {
            return &net_slots[i];
        }
    }
    return NULL;
}

static net_reasm_slot *slot_alloc(void)
{
    size_t i;

    for (i = 0; i < NET_REASM_SLOTS; i++) {
        if (!net_slots[i].used) {
            memset(&net_slots[i], 0, sizeof net_slots[i]);
            net_slots[i].used = 1;
            return &net_slots[i];
        }
    }
    return NULL;
}

/*
 * Store one fragment in a slot.  Every destination byte must still be free;
 * a partial copy is never made.  Returns 0 or -NET_EOVERLAP.
 */
static int slot_store(net_reasm_slot *s, size_t off, const unsigned char *src,
                      size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (s->have[off + i]) {
            return -NET_EOVERLAP;
        }
    }
    for (i = 0; i < n; i++) {
        s->data[off + i] = src[i];
        s->have[off + i] = 1;
    }
    s->received += n;
    return 0;
}

static int slot_deliver(net_reasm_slot *s, net_datagram *out)
{
    out->src_ip = s->src_ip;
    out->dst_ip = s->dst_ip;
    out->src_port = s->src_port;
    out->dst_port = s->dst_port;
    out->len = (size_t)s->total - 8u;
    if (out->len > 0) {
        memcpy(out->data, s->data + 8, out->len);
    }
    s->used = 0;
    return 1;
}

int net_init(void)
{
    memset(net_slots, 0, sizeof net_slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    size_t ihl;
    size_t payload_len;
    size_t frag_off;
    uint16_t total;
    uint16_t frag_field;
    uint16_t udp_len;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    int mf;
    int df;

    if (frame == NULL || out == NULL) {
        return -NET_EINVAL;
    }
    if (len < 20) {
        return -NET_EINVAL;
    }

    if ((frame[0] >> 4) != 4) {
        return -NET_EINVAL;
    }
    ihl = (size_t)(frame[0] & 0x0Fu) * 4u;
    if (ihl < 20 || ihl > len) {
        return -NET_EINVAL;
    }
    if (!header_checksum_ok(frame, ihl)) {
        return -NET_ECHECKSUM;
    }

    total = rd16(frame + 2);
    if ((size_t)total < ihl || (size_t)total > len) {
        return -NET_EINVAL;
    }
    if (frame[9] != 17) {
        return -NET_EPROTO;
    }

    frag_field = rd16(frame + 6);
    df = (frag_field & 0x4000u) != 0;
    mf = (frag_field & 0x2000u) != 0;
    frag_off = (size_t)(frag_field & 0x1FFFu) * 8u;

    if (df && (mf || frag_off != 0)) {
        return -NET_EINVAL;
    }

    payload_len = (size_t)total - ihl;

    if (frag_off > NET_MAX_IP_PAYLOAD ||
        payload_len > NET_MAX_IP_PAYLOAD - frag_off) {
        return -NET_EBIG;
    }
    if (payload_len == 0) {
        return -NET_EINVAL;
    }
    if (mf && (payload_len % 8u) != 0) {
        return -NET_EINVAL;
    }

    src_ip = rd32(frame + 12);
    dst_ip = rd32(frame + 16);
    id = rd16(frame + 4);

    if (frag_off == 0 && !mf) {
        /* Unfragmented UDP datagram. */
        if (payload_len < 8) {
            return -NET_EINVAL;
        }
        udp_len = rd16(frame + ihl + 4);
        if (udp_len < 8) {
            return -NET_EINVAL;
        }
        if ((size_t)udp_len > payload_len) {
            return -NET_EINVAL;
        }
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM) {
            return -NET_EBIG;
        }

        out->src_ip = src_ip;
        out->dst_ip = dst_ip;
        out->src_port = rd16(frame + ihl);
        out->dst_port = rd16(frame + ihl + 2);
        out->len = (size_t)udp_len - 8u;
        if (out->len > 0) {
            memcpy(out->data, frame + ihl + 8, out->len);
        }
        return 1;
    }

    if (frag_off == 0) {
        /* First fragment: carries the UDP header and starts the datagram. */
        net_reasm_slot *s;

        if (payload_len < 8) {
            return -NET_EINVAL;
        }
        udp_len = rd16(frame + ihl + 4);
        if (udp_len < 8) {
            return -NET_EINVAL;
        }
        if ((size_t)udp_len > NET_MAX_IP_PAYLOAD) {
            return -NET_EBIG;
        }
        if (payload_len > (size_t)udp_len) {
            return -NET_EINVAL;
        }
        if ((size_t)udp_len <= payload_len) {
            /* More fragments are promised but no byte can follow. */
            return -NET_EINVAL;
        }

        s = slot_find(src_ip, dst_ip, id);
        if (s == NULL) {
            s = slot_alloc();
            if (s == NULL) {
                return -NET_ENOSPC;
            }
            s->src_ip = src_ip;
            s->dst_ip = dst_ip;
            s->id = id;
            s->src_port = rd16(frame + ihl);
            s->dst_port = rd16(frame + ihl + 2);
            s->total = udp_len;
        }
        if (slot_store(s, 0, frame + ihl, payload_len) < 0) {
            return -NET_EOVERLAP;
        }
        if (s->received == (size_t)s->total) {
            return slot_deliver(s, out);
        }
        return 0;
    }

    /* Later fragment: must join a datagram started by a first fragment. */
    {
        net_reasm_slot *s = slot_find(src_ip, dst_ip, id);
        size_t end;

        if (s == NULL) {
            return -NET_EFRAG;
        }
        end = frag_off + payload_len;
        if (end > (size_t)s->total) {
            return -NET_EINVAL;
        }
        if (mf) {
            if (end >= (size_t)s->total) {
                return -NET_EINVAL;
            }
        } else {
            if (end != (size_t)s->total) {
                return -NET_EINVAL;
            }
        }
        if (slot_store(s, frag_off, frame + ihl, payload_len) < 0) {
            return -NET_EOVERLAP;
        }
        if (s->received == (size_t)s->total) {
            return slot_deliver(s, out);
        }
        return 0;
    }
}
