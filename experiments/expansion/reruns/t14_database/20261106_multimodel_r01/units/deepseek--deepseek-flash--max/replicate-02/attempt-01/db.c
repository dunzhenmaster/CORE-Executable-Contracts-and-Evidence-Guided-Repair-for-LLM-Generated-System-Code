#include "db.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Magic words that mark a live in-memory handle. */
#define DB_OPEN_MAGIC  UINT64_C(0x4B5644424F50454E)
#define DB_OPEN_MAGIC2 UINT64_C(0xA5C3D719E2846B0F)

/* Number of 48-byte entries the image can hold after its 16-byte header. */
#define DB_ENTRY_CAP ((DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES)

typedef struct {
    uint32_t key;
    unsigned char len;
    unsigned char used;
    unsigned char pad[2];
    unsigned char val[DB_MAX_VAL];
} db_rec;

typedef struct {
    uint32_t key;
    unsigned char op; /* 1 = put, 2 = delete */
    unsigned char len;
    unsigned char pad[2];
    unsigned char val[DB_MAX_VAL];
} db_op;

typedef struct {
    uint64_t magic;
    uint64_t magic2;
    unsigned char *image;
    size_t image_len;
    uint32_t seq;      /* last committed transaction id */
    uint32_t count;    /* committed records in recs[] */
    uint32_t next_off; /* next free byte offset in the image */
    uint32_t active;   /* transaction active? */
    uint32_t txid;     /* id of the active transaction */
    uint32_t nops;     /* staged operations */
    db_rec recs[DB_MAX_RECORDS];
    db_op ops[DB_MAX_OPS];
} db_impl;

_Static_assert(sizeof(db_impl) <= DB_STATE_BYTES,
               "db_impl does not fit in db.opaque");

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static void wr32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static int bytes_zero(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static const unsigned char *entry_at(const unsigned char *image, size_t index)
{
    return image + DB_HEADER_BYTES + index * DB_ENTRY_BYTES;
}

static uint32_t entry_sum(const unsigned char *e)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < 36; i++) {
        sum += (uint32_t)e[i];
    }
    return sum;
}

static int entry_valid(const unsigned char *e)
{
    unsigned char op;
    unsigned char len;

    if (e[6] != 0 || e[7] != 0) {
        return 0;
    }
    if (!bytes_zero(e + 40, 8)) {
        return 0;
    }
    if (rd32(e + 36) != entry_sum(e)) {
        return 0;
    }
    if (rd32(e) == 0) {
        return 0;
    }
    op = e[4];
    len = e[5];
    if (op == 1) {
        if (len > DB_MAX_VAL) {
            return 0;
        }
    } else if (op == 2 || op == 3) {
        if (len != 0) {
            return 0;
        }
    } else {
        return 0;
    }
    /* Value payload must be zero padded up to byte 35. */
    if (!bytes_zero(e + 12 + (size_t)len, 36 - (12 + (size_t)len))) {
        return 0;
    }
    return 1;
}

static int rec_find(const db_rec *recs, uint32_t count, uint32_t key)
{
    uint32_t i;
    for (i = 0; i < count; i++) {
        if (recs[i].used && recs[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

/* Apply ops in order. Returns -DB_EFULL if the table would exceed capacity. */
static int ops_apply(uint32_t *count, db_rec *recs,
                     const db_op *ops, size_t nops)
{
    size_t i;
    for (i = 0; i < nops; i++) {
        int idx = rec_find(recs, *count, ops[i].key);
        if (ops[i].op == 1) {
            if (idx >= 0) {
                recs[idx].len = ops[i].len;
                memcpy(recs[idx].val, ops[i].val, ops[i].len);
            } else {
                db_rec *r;
                if (*count >= DB_MAX_RECORDS) {
                    return -DB_EFULL;
                }
                r = &recs[*count];
                memset(r, 0, sizeof *r);
                r->key = ops[i].key;
                r->used = 1;
                r->len = ops[i].len;
                memcpy(r->val, ops[i].val, ops[i].len);
                (*count)++;
            }
        } else if (idx >= 0) {
            uint32_t j;
            for (j = (uint32_t)idx; j + 1 < *count; j++) {
                recs[j] = recs[j + 1];
            }
            (*count)--;
        }
    }
    return 0;
}

static void build_entry(unsigned char *e, uint32_t tx, unsigned char op,
                        unsigned char len, uint32_t key,
                        const unsigned char *val)
{
    memset(e, 0, DB_ENTRY_BYTES);
    wr32(e, tx);
    e[4] = op;
    e[5] = len;
    wr32(e + 8, key);
    if (len != 0) {
        memcpy(e + 12, val, len);
    }
    wr32(e + 36, entry_sum(e));
}

/* Rebuild the table by replaying complete transactions in the log. */
static int rebuild_state(db_impl *s, unsigned char *image)
{
    size_t n = 0;
    size_t i;
    size_t pos;

    for (i = 0; i < DB_ENTRY_CAP; i++) {
        if (bytes_zero(entry_at(image, i), DB_ENTRY_BYTES)) {
            break;
        }
        n++;
    }
    /* Once the log stops, every remaining entry slot must be untouched. */
    if (!bytes_zero(entry_at(image, n),
                    (DB_ENTRY_CAP - n) * DB_ENTRY_BYTES)) {
        return -DB_ECORRUPT;
    }
    for (i = 0; i < n; i++) {
        if (!entry_valid(entry_at(image, i))) {
            return -DB_ECORRUPT;
        }
    }

    s->count = 0;
    s->seq = 0;
    s->active = 0;
    s->nops = 0;
    s->txid = 0;

    pos = 0;
    while (pos < n) {
        const unsigned char *e = entry_at(image, pos);
        uint32_t tx = rd32(e);
        db_op ops[DB_MAX_OPS];
        size_t nops = 0;
        size_t q;
        int complete = 0;

        if (tx <= s->seq) {
            return -DB_ECORRUPT;
        }
        if (e[4] == 3) {
            /* Commit of an empty transaction. */
            s->seq = tx;
            pos++;
            continue;
        }
        q = pos;
        while (q < n) {
            const unsigned char *g = entry_at(image, q);
            if (rd32(g) != tx) {
                return -DB_ECORRUPT;
            }
            if (g[4] == 3) {
                complete = 1;
                break;
            }
            if (nops >= DB_MAX_OPS) {
                return -DB_ECORRUPT;
            }
            memset(&ops[nops], 0, sizeof ops[nops]);
            ops[nops].key = rd32(g + 8);
            ops[nops].op = g[4];
            ops[nops].len = g[5];
            memcpy(ops[nops].val, g + 12, g[5]);
            nops++;
            q++;
        }
        if (!complete) {
            /* A valid but unterminated trailing transaction is not durable;
             * stop and let the next commit overwrite it. */
            break;
        }
        if (ops_apply(&s->count, s->recs, ops, nops) != 0) {
            return -DB_ECORRUPT;
        }
        s->seq = tx;
        pos = q + 1;
    }

    s->next_off = (uint32_t)(DB_HEADER_BYTES + pos * DB_ENTRY_BYTES);
    return 0;
}

static int state_load(const db *d, db_impl *s)
{
    if (d == NULL) {
        return 0;
    }
    memcpy(s, d->opaque, sizeof *s);
    return s->magic == DB_OPEN_MAGIC && s->magic2 == DB_OPEN_MAGIC2;
}

static void state_save(db *d, const db_impl *s)
{
    if (d != NULL) {
        memcpy(d->opaque, s, sizeof *s);
    }
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_impl s;
    int rc;

    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, sizeof d->opaque);
    if (image == NULL || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    memset(&s, 0, sizeof s);
    s.image = image;
    s.image_len = image_len;
    s.next_off = DB_HEADER_BYTES;

    if (bytes_zero(image, DB_IMAGE_BYTES)) {
        memset(image, 0, DB_HEADER_BYTES);
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        wr16(image + 4, 1);
        rc = 0;
    } else if (memcmp(image, "KVDB", 4) != 0 ||
               rd16(image + 4) != 1 ||
               !bytes_zero(image + 6, 10)) {
        rc = -DB_ECORRUPT;
    } else {
        rc = rebuild_state(&s, image);
    }

    if (rc != 0) {
        return rc;
    }
    s.magic = DB_OPEN_MAGIC;
    s.magic2 = DB_OPEN_MAGIC2;
    state_save(d, &s);
    return 0;
}

int db_close(db *d)
{
    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, sizeof d->opaque);
    return 0;
}

int db_begin(db *d)
{
    db_impl s;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    if (s.active) {
        return -DB_EINVAL;
    }
    s.active = 1;
    s.txid = s.seq + 1;
    s.nops = 0;
    state_save(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_impl s;
    db_op *o;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.active) {
        return -DB_EINVAL;
    }
    if (len > DB_MAX_VAL) {
        return -DB_EINVAL;
    }
    if (len != 0 && val == NULL) {
        return -DB_EINVAL;
    }
    if (s.nops >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    o = &s.ops[s.nops];
    memset(o, 0, sizeof *o);
    o->key = key;
    o->op = 1;
    o->len = (unsigned char)len;
    if (len != 0) {
        memcpy(o->val, val, len);
    }
    s.nops++;
    state_save(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_impl s;
    db_op *o;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.active) {
        return -DB_EINVAL;
    }
    if (s.nops >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    o = &s.ops[s.nops];
    memset(o, 0, sizeof *o);
    o->key = key;
    o->op = 2;
    s.nops++;
    state_save(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_impl s;
    const unsigned char *val = NULL;
    size_t len = 0;
    int found = 0;
    int staged = 0;
    uint32_t i;

    if (out_len == NULL) {
        return -DB_EINVAL;
    }
    *out_len = 0;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }

    /* The newest staged operation for the key wins. */
    for (i = s.nops; i > 0; i--) {
        const db_op *o = &s.ops[i - 1];
        if (o->key == key) {
            staged = 1;
            if (o->op == 1) {
                val = o->val;
                len = o->len;
                found = 1;
            }
            break;
        }
    }
    if (!staged) {
        int idx = rec_find(s.recs, s.count, key);
        if (idx >= 0) {
            val = s.recs[idx].val;
            len = s.recs[idx].len;
            found = 1;
        }
    }
    if (!found) {
        return -DB_ENOENT;
    }
    if (len > out_cap) {
        return -DB_EINVAL;
    }
    if (len != 0 && out == NULL) {
        return -DB_EINVAL;
    }
    if (len != 0) {
        memcpy(out, val, len);
    }
    *out_len = len;
    return (long)len;
}

long db_count(db *d)
{
    db_impl s;
    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    return (long)s.count;
}

long db_seq(db *d)
{
    db_impl s;
    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    return (long)s.seq;
}

long db_commit(db *d)
{
    db_impl s;
    db_rec tmp[DB_MAX_RECORDS];
    uint32_t tcount;
    uint32_t tx;
    size_t slot;
    size_t off;
    uint32_t i;
    int rc;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.active) {
        return -DB_EINVAL;
    }

    tcount = s.count;
    memcpy(tmp, s.recs, sizeof tmp);
    rc = ops_apply(&tcount, tmp, s.ops, s.nops);
    if (rc != 0) {
        return rc;
    }

    slot = ((size_t)s.next_off - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    if (slot > DB_ENTRY_CAP) {
        return -DB_ECORRUPT;
    }
    if ((size_t)s.nops + 1 > (size_t)DB_ENTRY_CAP - slot) {
        return -DB_ENOSPC;
    }

    tx = s.txid;
    off = s.next_off;
    for (i = 0; i < s.nops; i++) {
        unsigned char *e = s.image + off;
        build_entry(e, tx, s.ops[i].op, s.ops[i].len, s.ops[i].key,
                    s.ops[i].val);
        off += DB_ENTRY_BYTES;
    }
    build_entry(s.image + off, tx, 3, 0, 0, NULL);
    off += DB_ENTRY_BYTES;
    if (off < DB_IMAGE_BYTES) {
        memset(s.image + off, 0, DB_IMAGE_BYTES - off);
    }

    memcpy(s.recs, tmp, sizeof tmp);
    s.count = tcount;
    s.seq = tx;
    s.next_off = (uint32_t)off;
    s.active = 0;
    s.nops = 0;
    s.txid = 0;
    state_save(d, &s);
    return (long)tx;
}

int db_rollback(db *d)
{
    db_impl s;

    if (!state_load(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.active) {
        return -DB_EINVAL;
    }
    s.active = 0;
    s.nops = 0;
    s.txid = 0;
    state_save(d, &s);
    return 0;
}
