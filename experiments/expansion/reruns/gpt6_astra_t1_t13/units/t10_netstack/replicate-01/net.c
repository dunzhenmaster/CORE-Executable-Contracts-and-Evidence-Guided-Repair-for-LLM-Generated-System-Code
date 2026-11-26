#include "net.h"

#include <string.h>

/* Fragment offsets include the UDP header, while the public size limit does not. */
enum {
    UDP_HEADER_BYTES = 8,
    UDP_CAPACITY = NET_MAX_DATAGRAM + UDP_HEADER_BYTES,
    REASSEMBLY_SLOTS = 4
};

typedef struct {
    int used;
    int saw_last;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t id;
    size_t udp_length;
    size_t received;
    unsigned char bytes[UDP_CAPACITY];
    unsigned char present[UDP_CAPACITY];
} reassembly_slot;

static reassembly_slot slots[REASSEMBLY_SLOTS];

static uint16_t read16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int valid_checksum(const unsigned char *p, size_t length)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < length; i += 2)
        sum += read16(p + i);
    while (sum >> 16)
        sum = (sum & 0xffffu) + (sum >> 16);
    return sum == 0xffffu;
}

static reassembly_slot *find_slot(uint32_t src, uint32_t dst, uint16_t id)
{
    size_t i;

    for (i = 0; i < REASSEMBLY_SLOTS; ++i) {
        if (slots[i].used && slots[i].src_ip == src && slots[i].dst_ip == dst
            && slots[i].id == id)
            return &slots[i];
    }
    return NULL;
}

static reassembly_slot *free_slot(void)
{
    size_t i;

    for (i = 0; i < REASSEMBLY_SLOTS; ++i) {
        if (!slots[i].used)
            return &slots[i];
    }
    return NULL;
}

/* A structurally invalid continuation or any overlap discards its datagram. */
static int discard(reassembly_slot *slot, int error)
{
    if (slot != NULL)
        memset(slot, 0, sizeof *slot);
    return -error;
}

static int deliver(net_datagram *out, uint32_t src, uint32_t dst,
                   const unsigned char *udp, size_t udp_length)
{
    uint16_t src_port = read16(udp);
    uint16_t dst_port = read16(udp + 2);
    size_t payload_length = udp_length - UDP_HEADER_BYTES;

    memmove(out->data, udp + UDP_HEADER_BYTES, payload_length);
    out->src_ip = src;
    out->dst_ip = dst;
    out->src_port = src_port;
    out->dst_port = dst_port;
    out->len = payload_length;
    return 1;
}

int net_init(void)
{
    memset(slots, 0, sizeof slots);
    return 0;
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    size_t ihl, total, fragment_length, offset, end, i;
    uint16_t flags, id;
    uint32_t src, dst;
    int more;
    const unsigned char *fragment;
    reassembly_slot *slot;

    if (frame == NULL || out == NULL || len < 20)
        return -NET_EINVAL;
    if ((frame[0] >> 4) != 4 || (frame[0] & 15u) < 5)
        return -NET_EINVAL;

    ihl = (size_t)(frame[0] & 15u) * 4u;
    if (ihl > len)
        return -NET_EINVAL;
    total = read16(frame + 2);
    if (total < ihl || total > len)
        return -NET_EINVAL;
    if (!valid_checksum(frame, ihl))
        return -NET_ECHECKSUM;
    if (frame[9] != 17)
        return -NET_EPROTO;

    flags = read16(frame + 6);
    more = (flags & 0x2000u) != 0;
    offset = (size_t)(flags & 0x1fffu) * 8u;
    if ((flags & 0x8000u) != 0
        || ((flags & 0x4000u) != 0 && (more || offset != 0)))
        return -NET_EINVAL;

    src = read32(frame + 12);
    dst = read32(frame + 16);
    id = read16(frame + 4);
    slot = find_slot(src, dst, id);
    fragment = frame + ihl;
    fragment_length = total - ihl;

    if (fragment_length == 0 || (more && fragment_length % 8u != 0))
        return discard(slot, NET_EINVAL);
    if (offset > UDP_CAPACITY || fragment_length > UDP_CAPACITY - offset)
        return discard(slot, NET_EBIG);
    end = offset + fragment_length;

    if (offset == 0) {
        size_t udp_length;

        if (fragment_length < UDP_HEADER_BYTES)
            return discard(slot, NET_EINVAL);
        udp_length = read16(fragment + 4);
        if (udp_length < UDP_HEADER_BYTES)
            return discard(slot, NET_EINVAL);
        if (udp_length > UDP_CAPACITY)
            return discard(slot, NET_EBIG);
        if ((!more && fragment_length != udp_length)
            || (more && fragment_length >= udp_length))
            return discard(slot, NET_EINVAL);
        if (slot != NULL)
            return discard(slot, NET_EOVERLAP);

        /* A standalone datagram needs no slot, even when the table is full. */
        if (!more)
            return deliver(out, src, dst, fragment, udp_length);

        slot = free_slot();
        if (slot == NULL)
            return -NET_ENOSPC;
        memset(slot, 0, sizeof *slot);
        slot->used = 1;
        slot->src_ip = src;
        slot->dst_ip = dst;
        slot->id = id;
        slot->udp_length = udp_length;
    } else if (slot == NULL) {
        return -NET_EFRAG;
    }

    /* UDP length supplies an exact bound even if the last fragment arrives early. */
    if (end > slot->udp_length || (!more && end != slot->udp_length)
        || (more && end >= slot->udp_length))
        return discard(slot, NET_EINVAL);

    for (i = offset; i < end; ++i) {
        if (slot->present[i])
            return discard(slot, NET_EOVERLAP);
    }
    memcpy(slot->bytes + offset, fragment, fragment_length);
    memset(slot->present + offset, 1, fragment_length);
    slot->received += fragment_length;
    if (!more)
        slot->saw_last = 1;

    if (slot->saw_last && slot->received == slot->udp_length) {
        int result = deliver(out, slot->src_ip, slot->dst_ip,
                             slot->bytes, slot->udp_length);
        memset(slot, 0, sizeof *slot);
        return result;
    }
    return 0;
}
