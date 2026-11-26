#include "net.h"

#include <string.h>

/*
 * Tiny IPv4/UDP receive path with fragment reassembly.
 *
 * All state is a fixed static table of reassembly slots; there is no heap,
 * threading, signal use or I/O. A slot is created by the offset-0 fragment
 * (which carries the 8-byte UDP header) and is freed when the datagram is
 * delivered or when it becomes undeliverable.
 */

#define NET_SLOTS 16

/* Reassembly covers the UDP header too, so the raw buffer is 8 bytes larger. */
#define SLOT_CAP (NET_MAX_DATAGRAM + 8)
#define BM_WORDS ((SLOT_CAP + 31u) / 32u)

typedef struct {
    int used;
    int have_hdr;       /* the offset-0 fragment with the UDP header arrived */
    int have_total;     /* a fragment with MF=0 determined the total length */
    uint32_t src_ip;    /* host byte order */
    uint32_t dst_ip;
    uint16_t id;        /* IPv4 identification, host byte order */
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t udp_len;   /* UDP length field (includes the 8-byte header) */
    size_t total;       /* total reassembled bytes including UDP header */
    size_t recv_bytes;  /* number of distinct bytes currently present */
    unsigned char buf[SLOT_CAP];
    uint32_t have_bm[BM_WORDS]; /* bitmap: which bytes of buf are valid */
} slot_t;

static slot_t slots[NET_SLOTS];

int net_init(void)
{
    memset(slots, 0, sizeof(slots));
    return 0;
}

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* IPv4 header checksum: one's-complement sum over an even number of bytes. */
static int header_checksum_ok(const unsigned char *p, size_t n)
{
    uint32_t sum = 0;

    for (size_t i = 0; i < n; i += 2)
        sum += (uint32_t)(((unsigned)p[i] << 8) | (unsigned)p[i + 1]);
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (sum & 0xFFFFu) == 0xFFFFu;
}

static void slot_drop(slot_t *s)
{
    memset(s, 0, sizeof(*s));
}

int net_rx(const unsigned char *frame, size_t len, net_datagram *out)
{
    if (frame == NULL || out == NULL)
        return -NET_EINVAL;

    /* ---- IPv4 header structure ------------------------------------------- */
    if (len < 20)
        return -NET_EINVAL;

    unsigned ver_ihl = frame[0];
    if ((ver_ihl >> 4) != 4)
        return -NET_EINVAL;

    unsigned ihl_words = ver_ihl & 0x0Fu;
    if (ihl_words < 5)
        return -NET_EINVAL;
    size_t ihl = (size_t)ihl_words * 4u;
    if (ihl > len)
        return -NET_EINVAL;

    uint16_t total_len = rd16(frame + 2);
    if ((size_t)total_len < ihl || (size_t)total_len > len)
        return -NET_EINVAL;

    if (!header_checksum_ok(frame, ihl))
        return -NET_ECHECKSUM;

    if (frame[9] != 17)
        return -NET_EPROTO;

    /* ---- Fragment fields -------------------------------------------------- */
    uint16_t ident = rd16(frame + 4);
    uint16_t flags_off = rd16(frame + 6);
    if (flags_off & 0x8000u)          /* reserved flag bit must be zero */
        return -NET_EINVAL;
    int more_frags = (flags_off & 0x2000u) != 0;
    size_t offset = (size_t)(flags_off & 0x1FFFu) * 8u;

    size_t frag_len = (size_t)total_len - ihl;
    size_t end = offset + frag_len;
    if (end < offset || end > SLOT_CAP)
        return -NET_EBIG;

    uint32_t src_ip = rd32(frame + 12);
    uint32_t dst_ip = rd32(frame + 16);

    /* ---- Locate or create the reassembly slot ----------------------------- */
    slot_t *s = NULL;
    for (int i = 0; i < NET_SLOTS; i++) {
        if (slots[i].used && slots[i].src_ip == src_ip &&
            slots[i].dst_ip == dst_ip && slots[i].id == ident) {
            s = &slots[i];
            break;
        }
    }

    if (s == NULL) {
        if (offset != 0)
            return -NET_EFRAG;
        for (int i = 0; i < NET_SLOTS; i++) {
            if (!slots[i].used) {
                s = &slots[i];
                break;
            }
        }
        if (s == NULL)
            return -NET_ENOSPC;
        memset(s, 0, sizeof(*s));
        s->used = 1;
        s->src_ip = src_ip;
        s->dst_ip = dst_ip;
        s->id = ident;
    }

    /* ---- UDP header is only present in the offset-0 fragment -------------- */
    if (offset == 0 && !s->have_hdr) {
        if (frag_len < 8) {
            slot_drop(s);
            return -NET_EINVAL;
        }
        uint16_t udp_len = rd16(frame + ihl + 4);
        if (udp_len < 8) {
            slot_drop(s);
            return -NET_EINVAL;
        }
        if ((size_t)udp_len - 8u > NET_MAX_DATAGRAM) {
            slot_drop(s);
            return -NET_EBIG;
        }
        s->src_port = rd16(frame + ihl);
        s->dst_port = rd16(frame + ihl + 2);
        s->udp_len = udp_len;
        s->have_hdr = 1;
    }

    /* Fragments must not extend past the UDP-declared datagram length. */
    if (s->have_hdr && end > (size_t)s->udp_len) {
        slot_drop(s);
        return -NET_EINVAL;
    }

    /* ---- Overlap check before touching the buffer ------------------------- */
    for (size_t i = offset; i < end; i++) {
        if (s->have_bm[i >> 5] & (1u << (i & 31u)))
            return -NET_EOVERLAP;   /* drop this fragment, keep the slot */
    }

    if (frag_len != 0)
        memcpy(s->buf + offset, frame + ihl, frag_len);
    for (size_t i = offset; i < end; i++)
        s->have_bm[i >> 5] |= (1u << (i & 31u));
    s->recv_bytes += frag_len;

    /* ---- Last fragment fixes the total datagram length -------------------- */
    if (!more_frags) {
        if (s->have_total && s->total != end) {
            slot_drop(s);
            return -NET_EINVAL;
        }
        if (s->have_hdr && (size_t)s->udp_len != end) {
            slot_drop(s);
            return -NET_EINVAL;
        }
        s->have_total = 1;
        s->total = end;
    }

    /* ---- Deliver once every byte is present ------------------------------- */
    if (s->have_hdr && s->have_total && s->recv_bytes == s->total) {
        out->src_ip = s->src_ip;
        out->dst_ip = s->dst_ip;
        out->src_port = s->src_port;
        out->dst_port = s->dst_port;
        out->len = s->total - 8u;
        if (out->len != 0)
            memcpy(out->data, s->buf + 8, out->len);
        slot_drop(s);
        return 1;
    }

    return 0;
}
