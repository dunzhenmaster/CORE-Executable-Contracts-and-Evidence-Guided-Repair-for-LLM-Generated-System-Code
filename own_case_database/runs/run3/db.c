#include "db.h"

#include <string.h>

#define STATE_MAGIC 0x4244564bUL

#define OP_PUT    1u
#define OP_DEL    2u
#define OP_COMMIT 3u

typedef struct {
    uint32_t key;
    uint32_t len;
    unsigned char val[DB_MAX_VAL];
} rec;

typedef struct {
    uint32_t key;
    unsigned char kind;
    unsigned char len;
    unsigned char pad[2];
    unsigned char val[DB_MAX_VAL];
} staged;

typedef struct {
    uint32_t magic;
    uint32_t open;
    uint32_t txn;
    uint32_t seq;
    uint32_t log_used;
    uint32_t log_cap;
    uint32_t count;
    uint32_t nops;
    size_t image_len;
    unsigned char *image;
    rec table[DB_MAX_RECORDS];
    staged ops[DB_MAX_OPS];
} state;

_Static_assert(sizeof(state) <= DB_STATE_BYTES,
               "private state does not fit in db.opaque");

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t entry_checksum(const unsigned char *e)
{
    uint32_t sum = 0;
    uint32_t i;

    for (i = 0; i < 36u; i++) sum += (uint32_t)e[i];
    return sum;
}

static int entry_is_zero(const unsigned char *e)
{
    uint32_t i;

    for (i = 0; i < (uint32_t)DB_ENTRY_BYTES; i++) {
        if (e[i] != 0) return 0;
    }
    return 1;
}

static void make_entry(unsigned char *e, uint32_t txn, unsigned char op,
                       unsigned char len, uint32_t key,
                       const unsigned char *val)
{
    memset(e, 0, DB_ENTRY_BYTES);
    wr32(e + 0, txn);
    e[4] = op;
    e[5] = len;
    wr32(e + 8, key);
    if (len != 0) memcpy(e + 12, val, (size_t)len);
    wr32(e + 36, entry_checksum(e));
}

typedef struct {
    uint32_t txn;
    uint32_t key;
    unsigned char op;
    unsigned char len;
} parsed_entry;

static int parse_entry(const unsigned char *e, parsed_entry *pe)
{
    uint32_t i;
    uint32_t txn = rd32(e + 0);
    unsigned char op = e[4];
    unsigned char len = e[5];

    if (txn == 0) return -1;
    if (e[6] != 0 || e[7] != 0) return -1;
    for (i = 40u; i < (uint32_t)DB_ENTRY_BYTES; i++) {
        if (e[i] != 0) return -1;
    }
    if (entry_checksum(e) != rd32(e + 36)) return -1;
    if (op == OP_PUT) {
        if ((uint32_t)len > (uint32_t)DB_MAX_VAL) return -1;
    } else if (op == OP_DEL || op == OP_COMMIT) {
        if (len != 0) return -1;
    } else {
        return -1;
    }
    for (i = (uint32_t)len; i < (uint32_t)DB_MAX_VAL; i++) {
        if (e[12 + i] != 0) return -1;
    }

    pe->txn = txn;
    pe->key = rd32(e + 8);
    pe->op = op;
    pe->len = len;
    return 0;
}

/*
 * Compute the table produced by applying s->ops[0..s->nops) followed by
 * extra[0..nextra) to the current committed table.  Returns -DB_EFULL if the
 * result would exceed DB_MAX_RECORDS.
 */
static int build_final(const state *s, const staged *extra, uint32_t nextra,
                       rec *out, uint32_t *out_count)
{
    uint32_t keys[DB_MAX_RECORDS + DB_MAX_OPS];
    uint32_t nk = 0;
    uint32_t total = s->nops + nextra;
    uint32_t i, j;

    for (i = 0; i < s->count; i++) keys[nk++] = s->table[i].key;

    for (i = 0; i < total; i++) {
        const staged *op = (i < s->nops) ? &s->ops[i] : &extra[i - s->nops];

        if (op->kind == OP_PUT) {
            int found = 0;
            for (j = 0; j < nk; j++) {
                if (keys[j] == op->key) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                if (nk >= (uint32_t)(DB_MAX_RECORDS + DB_MAX_OPS))
                    return -DB_EFULL;
                keys[nk++] = op->key;
            }
        } else {
            for (j = 0; j < nk; j++) {
                if (keys[j] == op->key) {
                    keys[j] = keys[nk - 1];
                    nk--;
                    break;
                }
            }
        }
    }

    if (nk > (uint32_t)DB_MAX_RECORDS) return -DB_EFULL;

    for (i = 0; i < nk; i++) {
        uint32_t key = keys[i];
        int decided = 0;
        int have = 0;
        unsigned char val[DB_MAX_VAL];
        uint32_t vlen = 0;

        for (j = total; j > 0; j--) {
            const staged *op = (j - 1 < s->nops)
                                   ? &s->ops[j - 1]
                                   : &extra[j - 1 - s->nops];
            if (op->key == key) {
                decided = 1;
                if (op->kind == OP_PUT) {
                    vlen = op->len;
                    if (vlen != 0) memcpy(val, op->val, (size_t)vlen);
                    have = 1;
                }
                break;
            }
        }
        if (!decided) {
            for (j = 0; j < s->count; j++) {
                if (s->table[j].key == key) {
                    vlen = s->table[j].len;
                    if (vlen != 0) memcpy(val, s->table[j].val, (size_t)vlen);
                    have = 1;
                    break;
                }
            }
        }
        if (!have) return -DB_ECORRUPT;

        out[i].key = key;
        out[i].len = vlen;
        if (vlen != 0) memcpy(out[i].val, val, (size_t)vlen);
    }

    *out_count = nk;
    return 0;
}

static int state_load(const db *d, state *s)
{
    if (d == NULL) return 0;
    memcpy(s, d->opaque, sizeof *s);
    if (s->magic != STATE_MAGIC || s->open == 0) return 0;
    return 1;
}

static void state_save(db *d, const state *s)
{
    memcpy(d->opaque, s, sizeof *s);
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    state s;
    size_t k;
    uint32_t i, j;
    int all_zero = 1;
    int ended = 0;
    uint32_t cur_txn = 0;
    int overflow = 0;

    if (d == NULL) return -DB_EINVAL;
    memset(d->opaque, 0, DB_STATE_BYTES);
    if (image == NULL || image_len < DB_IMAGE_BYTES) return -DB_EINVAL;

    memset(&s, 0, sizeof s);
    s.magic = STATE_MAGIC;
    s.open = 1;
    s.image = image;
    s.image_len = image_len;
    s.log_cap = (uint32_t)((image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES);

    for (k = 0; k < image_len; k++) {
        if (image[k] != 0) {
            all_zero = 0;
            break;
        }
    }

    if (all_zero) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        image[4] = 1;
        image[5] = 0;
        for (i = 6; i < (uint32_t)DB_HEADER_BYTES; i++) image[i] = 0;
        state_save(d, &s);
        return 0;
    }

    if (!(image[0] == 'K' && image[1] == 'V' && image[2] == 'D' &&
          image[3] == 'B'))
        return -DB_ECORRUPT;
    if (image[4] != 1 || image[5] != 0) return -DB_ECORRUPT;
    for (i = 6; i < (uint32_t)DB_HEADER_BYTES; i++) {
        if (image[i] != 0) return -DB_ECORRUPT;
    }

    for (i = 0; i < s.log_cap; i++) {
        const unsigned char *e =
            image + DB_HEADER_BYTES + (size_t)i * DB_ENTRY_BYTES;
        parsed_entry pe;
        int rc;

        if (entry_is_zero(e)) {
            ended = 1;
            break;
        }
        if (parse_entry(e, &pe) != 0) return -DB_ECORRUPT;

        if (pe.op == OP_COMMIT) {
            rec out[DB_MAX_RECORDS];
            uint32_t nc = 0;

            if (cur_txn != 0) {
                if (pe.txn != cur_txn) return -DB_ECORRUPT;
            } else if (pe.txn <= s.seq) {
                return -DB_ECORRUPT;
            }
            if (overflow) return -DB_ECORRUPT;
            rc = build_final(&s, NULL, 0, out, &nc);
            if (rc != 0) return -DB_ECORRUPT;
            memcpy(s.table, out, sizeof(rec) * (size_t)nc);
            s.count = nc;
            s.seq = pe.txn;
            s.nops = 0;
            cur_txn = 0;
            overflow = 0;
            s.log_used = i + 1;
        } else {
            if (cur_txn == 0) {
                if (pe.txn <= s.seq) return -DB_ECORRUPT;
                cur_txn = pe.txn;
                s.nops = 0;
                overflow = 0;
            } else if (pe.txn != cur_txn) {
                return -DB_ECORRUPT;
            }
            if (s.nops >= (uint32_t)DB_MAX_OPS) {
                overflow = 1;
            } else {
                s.ops[s.nops].key = pe.key;
                s.ops[s.nops].kind = pe.op;
                s.ops[s.nops].len = pe.len;
                if (pe.len != 0)
                    memcpy(s.ops[s.nops].val, e + 12, (size_t)pe.len);
                s.nops++;
            }
        }
    }

    if (ended) {
        for (j = i; j < s.log_cap; j++) {
            const unsigned char *e =
                image + DB_HEADER_BYTES + (size_t)j * DB_ENTRY_BYTES;
            if (!entry_is_zero(e)) return -DB_ECORRUPT;
        }
    }

    s.nops = 0;
    s.txn = 0;
    state_save(d, &s);
    return 0;
}

int db_close(db *d)
{
    if (d == NULL) return -DB_EINVAL;
    memset(d->opaque, 0, DB_STATE_BYTES);
    return 0;
}

int db_begin(db *d)
{
    state s;

    if (!state_load(d, &s)) return -DB_EINVAL;
    if (s.txn) return -DB_EINVAL;
    s.txn = 1;
    s.nops = 0;
    state_save(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    state s;
    staged cand;
    rec out[DB_MAX_RECORDS];
    uint32_t nc = 0;
    int rc;

    if (!state_load(d, &s)) return -DB_EINVAL;
    if (!s.txn) return -DB_EINVAL;
    if (len > (size_t)DB_MAX_VAL) return -DB_EINVAL;
    if (len != 0 && val == NULL) return -DB_EINVAL;
    if (s.nops >= (uint32_t)DB_MAX_OPS) return -DB_EFULL;

    memset(&cand, 0, sizeof cand);
    cand.key = key;
    cand.kind = (unsigned char)OP_PUT;
    cand.len = (unsigned char)len;
    if (len != 0) memcpy(cand.val, val, len);

    rc = build_final(&s, &cand, 1, out, &nc);
    if (rc != 0) return rc;

    s.ops[s.nops] = cand;
    s.nops++;
    state_save(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    state s;

    if (!state_load(d, &s)) return -DB_EINVAL;
    if (!s.txn) return -DB_EINVAL;
    if (s.nops >= (uint32_t)DB_MAX_OPS) return -DB_EFULL;

    memset(&s.ops[s.nops], 0, sizeof s.ops[s.nops]);
    s.ops[s.nops].key = key;
    s.ops[s.nops].kind = (unsigned char)OP_DEL;
    s.nops++;
    state_save(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    state s;
    const unsigned char *val = NULL;
    size_t vlen = 0;
    int found = 0;
    int decided = 0;
    uint32_t i;

    if (out_len == NULL) return -DB_EINVAL;
    *out_len = 0;
    if (!state_load(d, &s)) return -DB_EINVAL;

    for (i = s.nops; i > 0; i--) {
        if (s.ops[i - 1].key == key) {
            decided = 1;
            if (s.ops[i - 1].kind == OP_PUT) {
                val = s.ops[i - 1].val;
                vlen = (size_t)s.ops[i - 1].len;
                found = 1;
            }
            break;
        }
    }
    if (!decided) {
        for (i = 0; i < s.count; i++) {
            if (s.table[i].key == key) {
                val = s.table[i].val;
                vlen = (size_t)s.table[i].len;
                found = 1;
                break;
            }
        }
    }

    if (!found) return -DB_ENOENT;
    if (vlen > out_cap) return -DB_EINVAL;
    if (vlen != 0) {
        if (out == NULL) return -DB_EINVAL;
        memcpy(out, val, vlen);
    }
    *out_len = vlen;
    return (long)vlen;
}

long db_count(db *d)
{
    state s;

    if (!state_load(d, &s)) return -DB_EINVAL;
    return (long)s.count;
}

long db_seq(db *d)
{
    state s;

    if (!state_load(d, &s)) return -DB_EINVAL;
    return (long)s.seq;
}

long db_commit(db *d)
{
    state s;
    rec out[DB_MAX_RECORDS];
    uint32_t nc = 0;
    uint32_t need;
    uint32_t txn;
    uint32_t i;
    unsigned char *p;
    size_t tail;
    size_t end;
    int rc;

    if (!state_load(d, &s)) return -DB_EINVAL;
    if (!s.txn) return -DB_EINVAL;

    need = s.nops + 1u;
    if (s.log_used > s.log_cap || need > s.log_cap - s.log_used)
        return -DB_ENOSPC;

    rc = build_final(&s, NULL, 0, out, &nc);
    if (rc != 0) return rc;

    if (s.seq == 0xffffffffu) return -DB_EINVAL;
    txn = s.seq + 1u;

    p = s.image + DB_HEADER_BYTES + (size_t)s.log_used * DB_ENTRY_BYTES;
    for (i = 0; i < s.nops; i++) {
        make_entry(p, txn, s.ops[i].kind, s.ops[i].len, s.ops[i].key,
                   s.ops[i].val);
        p += DB_ENTRY_BYTES;
    }
    make_entry(p, txn, (unsigned char)OP_COMMIT, 0, 0, NULL);
    p += DB_ENTRY_BYTES;

    tail = (size_t)(p - s.image);
    end = DB_HEADER_BYTES + (size_t)s.log_cap * DB_ENTRY_BYTES;
    if (tail < end) memset(s.image + tail, 0, end - tail);

    memcpy(s.table, out, sizeof(rec) * (size_t)nc);
    s.count = nc;
    s.seq = txn;
    s.log_used += need;
    s.nops = 0;
    s.txn = 0;
    state_save(d, &s);
    return (long)txn;
}

int db_rollback(db *d)
{
    state s;

    if (!state_load(d, &s)) return -DB_EINVAL;
    if (!s.txn) return -DB_EINVAL;
    s.txn = 0;
    s.nops = 0;
    state_save(d, &s);
    return 0;
}
