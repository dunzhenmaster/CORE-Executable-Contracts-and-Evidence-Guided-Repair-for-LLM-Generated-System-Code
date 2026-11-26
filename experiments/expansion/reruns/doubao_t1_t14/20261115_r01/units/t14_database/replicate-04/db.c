#include "db.h"

#include <string.h>

/*
 * Implementation of the tiny transactional key/value store declared in db.h.
 *
 * The durable image is an append-only log: a 16-byte header followed by
 * 48-byte entries.  All mutable runtime state lives inside the caller-owned
 * db.opaque buffer (struct kv_state); nothing is allocated.
 */

#define OP_PUT    1u
#define OP_DEL    2u
#define OP_COMMIT 3u

typedef struct {
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
    unsigned char len;
    unsigned char used;
} kv_rec;

typedef struct {
    unsigned char op;       /* OP_PUT or OP_DEL */
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
    unsigned char len;
} kv_op;

struct kv_state {
    unsigned char *image;
    size_t image_len;
    size_t log_entries;     /* number of 48-byte entries currently in image */
    unsigned opened;
    unsigned in_tx;
    uint32_t seq;           /* last committed transaction id */
    size_t nrec;
    kv_rec table[DB_MAX_RECORDS];
    size_t nops;
    kv_op ops[DB_MAX_OPS];
};

static struct kv_state *state_of(db *d)
{
    return (struct kv_state *)(void *)d->opaque;
}

static void put_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t get_le32(const unsigned char *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_le16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
}

static uint16_t get_le16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* checksum = sum of bytes 0..35, modulo 2^32 */
static uint32_t checksum(const unsigned char *e)
{
    uint32_t sum = 0;
    int i;

    for (i = 0; i < 36; i++)
        sum += e[i];
    return sum;
}

static int table_put(kv_rec *t, size_t *n, uint32_t key,
                     const unsigned char *v, size_t len)
{
    size_t i;

    for (i = 0; i < *n; i++) {
        if (t[i].used && t[i].key == key) {
            t[i].len = (unsigned char)len;
            if (len)
                memcpy(t[i].val, v, len);
            return 0;
        }
    }
    if (*n >= DB_MAX_RECORDS)
        return -DB_EFULL;
    t[*n].used = 1;
    t[*n].key = key;
    t[*n].len = (unsigned char)len;
    if (len)
        memcpy(t[*n].val, v, len);
    (*n)++;
    return 0;
}

static void table_del(kv_rec *t, size_t *n, uint32_t key)
{
    size_t i;

    for (i = 0; i < *n; i++) {
        if (t[i].used && t[i].key == key) {
            size_t last = *n - 1;
            if (i != last)
                t[i] = t[last];
            memset(&t[last], 0, sizeof t[last]);
            (*n)--;
            return;
        }
    }
}

static void encode_entry(unsigned char *e, uint32_t txid, unsigned char op,
                         uint32_t key, const unsigned char *v,
                         unsigned char vlen)
{
    memset(e, 0, DB_ENTRY_BYTES);
    put_le32(e + 0, txid);
    e[4] = op;
    e[5] = vlen;
    /* e[6], e[7] stay zero */
    put_le32(e + 8, key);
    if (vlen)
        memcpy(e + 12, v, vlen);
    /* value area beyond vlen and bytes 40..47 stay zero */
    put_le32(e + 36, checksum(e));
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    struct kv_state *s;
    int header_zero;
    size_t i;
    uint32_t expected_tx;
    int in_tx;
    size_t cap_entries;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    s = state_of(d);
    memset(s, 0, sizeof *s);
    s->image = image;
    s->image_len = image_len;

    header_zero = 1;
    for (i = 0; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0) {
            header_zero = 0;
            break;
        }
    }

    if (header_zero) {
        /* Fresh, all-zero image: initialise the header. */
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        put_le16(image + 4, 1);
        /* bytes 6..15 remain zero */
        s->opened = 1;
        return 0;
    }

    /* Existing image: validate the header. */
    if (memcmp(image, "KVDB", 4) != 0)
        return -DB_ECORRUPT;
    if (get_le16(image + 4) != 1)
        return -DB_ECORRUPT;
    for (i = 6; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0)
            return -DB_ECORRUPT;
    }

    /* Replay the log. */
    cap_entries = (image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    expected_tx = 1;
    in_tx = 0;

    for (i = 0; i < cap_entries; i++) {
        const unsigned char *e = image + DB_HEADER_BYTES +
                                 i * DB_ENTRY_BYTES;
        uint32_t txid;
        unsigned char op;
        unsigned char vlen;
        int entry_zero;
        size_t j;

        entry_zero = 1;
        for (j = 0; j < DB_ENTRY_BYTES; j++) {
            if (e[j] != 0) {
                entry_zero = 0;
                break;
            }
        }
        if (entry_zero)
            break; /* end of appended log */

        txid = get_le32(e + 0);
        if (txid == 0)
            return -DB_ECORRUPT;

        op = e[4];
        vlen = e[5];
        if (op != OP_PUT && op != OP_DEL && op != OP_COMMIT)
            return -DB_ECORRUPT;
        if (op == OP_PUT) {
            if (vlen > DB_MAX_VAL)
                return -DB_ECORRUPT;
        } else if (vlen != 0) {
            return -DB_ECORRUPT;
        }
        if (e[6] != 0 || e[7] != 0)
            return -DB_ECORRUPT;
        if (get_le32(e + 36) != checksum(e))
            return -DB_ECORRUPT;
        for (j = 40; j < DB_ENTRY_BYTES; j++) {
            if (e[j] != 0)
                return -DB_ECORRUPT;
        }

        if (op == OP_COMMIT) {
            if (txid != expected_tx)
                return -DB_ECORRUPT;
            in_tx = 0;
            expected_tx++;
            s->seq = txid;
        } else {
            if (txid != expected_tx)
                return -DB_ECORRUPT;
            in_tx = 1;
            if (op == OP_PUT) {
                int rc = table_put(s->table, &s->nrec,
                                   get_le32(e + 8), e + 12, vlen);
                if (rc != 0)
                    return -DB_ECORRUPT;
            } else {
                table_del(s->table, &s->nrec, get_le32(e + 8));
            }
        }
    }

    if (in_tx)
        return -DB_ECORRUPT; /* transaction without a terminating commit */

    s->log_entries = i;
    s->opened = 1;
    return 0;
}

int db_close(db *d)
{
    struct kv_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    /* Discard any active transaction and mark the database closed. */
    memset(s, 0, sizeof *s);
    return 0;
}

int db_begin(db *d)
{
    struct kv_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened)
        return -DB_EINVAL;
    if (s->in_tx)
        return -DB_EINVAL;
    s->in_tx = 1;
    s->nops = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    struct kv_state *s;
    kv_op *o;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL || (len != 0 && val == NULL))
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    o = &s->ops[s->nops++];
    o->op = (unsigned char)OP_PUT;
    o->key = key;
    o->len = (unsigned char)len;
    if (len)
        memcpy(o->val, val, len);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    struct kv_state *s;
    kv_op *o;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    o = &s->ops[s->nops++];
    o->op = (unsigned char)OP_DEL;
    o->key = key;
    o->len = 0;
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    struct kv_state *s;
    size_t i;

    if (d == NULL || out == NULL || out_len == NULL) {
        if (out_len)
            *out_len = 0;
        return -DB_EINVAL;
    }
    s = state_of(d);
    if (!s->opened) {
        *out_len = 0;
        return -DB_EINVAL;
    }

    /* Staged writes take precedence; the latest staged op for the key wins. */
    if (s->in_tx) {
        for (i = s->nops; i-- > 0; ) {
            const kv_op *o = &s->ops[i];
            if (o->key != key)
                continue;
            if (o->op == OP_DEL) {
                *out_len = 0;
                return -DB_ENOENT;
            }
            *out_len = o->len;
            if (out_cap < o->len)
                return -DB_EINVAL;
            if (o->len)
                memcpy(out, o->val, o->len);
            return (long)o->len;
        }
    }

    for (i = 0; i < s->nrec; i++) {
        const kv_rec *r = &s->table[i];
        if (r->used && r->key == key) {
            *out_len = r->len;
            if (out_cap < r->len)
                return -DB_EINVAL;
            if (r->len)
                memcpy(out, r->val, r->len);
            return (long)r->len;
        }
    }

    *out_len = 0;
    return -DB_ENOENT;
}

long db_count(db *d)
{
    struct kv_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened)
        return -DB_EINVAL;
    return (long)s->nrec;
}

long db_seq(db *d)
{
    struct kv_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened)
        return -DB_EINVAL;
    return (long)s->seq;
}

long db_commit(db *d)
{
    struct kv_state *s;
    size_t cap_entries;
    kv_rec tmp[DB_MAX_RECORDS];
    size_t tmp_n;
    size_t i;
    uint32_t txid;
    unsigned char *p;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;

    cap_entries = (s->image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    if (s->log_entries + s->nops + 1 > cap_entries)
        return -DB_ENOSPC;

    /* Dry run against a copy so a failed commit changes nothing. */
    memcpy(tmp, s->table, sizeof s->table);
    tmp_n = s->nrec;
    for (i = 0; i < s->nops; i++) {
        const kv_op *o = &s->ops[i];
        if (o->op == OP_PUT) {
            int rc = table_put(tmp, &tmp_n, o->key, o->val, o->len);
            if (rc != 0)
                return rc; /* -DB_EFULL */
        } else {
            table_del(tmp, &tmp_n, o->key);
        }
    }

    /* Append the staged entries and a terminating commit entry. */
    txid = s->seq + 1;
    p = s->image + DB_HEADER_BYTES +
        s->log_entries * DB_ENTRY_BYTES;
    for (i = 0; i < s->nops; i++) {
        const kv_op *o = &s->ops[i];
        encode_entry(p, txid, o->op, o->key,
                     o->op == OP_PUT ? o->val : NULL, o->len);
        p += DB_ENTRY_BYTES;
    }
    encode_entry(p, txid, OP_COMMIT, 0, NULL, 0);

    /* Durable write succeeded: adopt the dry-run table and update metadata. */
    memcpy(s->table, tmp, sizeof s->table);
    s->nrec = tmp_n;
    s->log_entries += s->nops + 1;
    s->seq = txid;
    s->in_tx = 0;
    s->nops = 0;
    return (long)txid;
}

int db_rollback(db *d)
{
    struct kv_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = state_of(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;
    s->in_tx = 0;
    s->nops = 0;
    return 0;
}
