#include <string.h>

#include "db.h"

#define DB_MAGIC0 'K'
#define DB_MAGIC1 'V'
#define DB_MAGIC2 'D'
#define DB_MAGIC3 'B'
#define DB_VERSION 1

typedef struct {
    uint32_t key;
    uint8_t len;
    uint8_t present;
    uint8_t val[DB_MAX_VAL];
} Rec;

typedef struct {
    uint8_t op; /* 1 put, 2 delete */
    uint32_t key;
    uint8_t len;
    uint8_t val[DB_MAX_VAL];
} Staged;

typedef struct {
    unsigned char *image;
    size_t image_len;
    size_t used;
    int open;
    int active;
    uint32_t next_txn;
    uint32_t seq;
    int nrec;
    Rec recs[DB_MAX_RECORDS];
    int nops;
    Staged ops[DB_MAX_OPS];
} Store;

_Static_assert(sizeof(Store) <= DB_STATE_BYTES, "state does not fit");

static Store *state(db *d) {
    return (Store *)(void *)d->opaque;
}

static uint16_t rd16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
}

static void wr32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static uint32_t entry_sum(const unsigned char *e) {
    uint32_t s = 0;
    int i;
    for (i = 0; i < 36; i++) s += (uint32_t)e[i];
    return s;
}

static int entry_zero(const unsigned char *e) {
    int i;
    for (i = 0; i < DB_ENTRY_BYTES; i++) {
        if (e[i] != 0) return 0;
    }
    return 1;
}

static void write_header(unsigned char *image) {
    image[0] = DB_MAGIC0;
    image[1] = DB_MAGIC1;
    image[2] = DB_MAGIC2;
    image[3] = DB_MAGIC3;
    wr16(image + 4, DB_VERSION);
    memset(image + 6, 0, 10);
}

static void write_entry(unsigned char *e, uint32_t txn, unsigned op,
                        uint32_t key, const unsigned char *val, uint8_t len) {
    memset(e, 0, DB_ENTRY_BYTES);
    wr32(e, txn);
    e[4] = (unsigned char)op;
    e[5] = len;
    wr32(e + 8, key);
    if (op == 1 && len > 0) memcpy(e + 12, val, len);
    wr32(e + 36, entry_sum(e));
}

static int find_rec(Store *s, uint32_t key) {
    int i;
    for (i = 0; i < s->nrec; i++) {
        if (s->recs[i].key == key) return i;
    }
    return -1;
}

static int table_put(Rec recs[DB_MAX_RECORDS], int *nrec, uint32_t key,
                     const unsigned char *val, uint8_t len) {
    int i = -1;
    int k;
    for (k = 0; k < *nrec; k++) {
        if (recs[k].key == key) {
            i = k;
            break;
        }
    }
    if (i < 0) {
        if (*nrec >= DB_MAX_RECORDS) return -DB_EFULL;
        i = (*nrec)++;
        recs[i].key = key;
        recs[i].present = 1;
    }
    recs[i].len = len;
    memset(recs[i].val, 0, DB_MAX_VAL);
    if (len > 0) memcpy(recs[i].val, val, len);
    return 0;
}

static int table_del(Rec recs[DB_MAX_RECORDS], int *nrec, uint32_t key) {
    int i = -1;
    int k;
    for (k = 0; k < *nrec; k++) {
        if (recs[k].key == key) {
            i = k;
            break;
        }
    }
    if (i < 0) return 0;
    for (k = i; k + 1 < *nrec; k++) recs[k] = recs[k + 1];
    (*nrec)--;
    return 0;
}

static int apply_ops(Store *s, const Staged *ops, int nops) {
    int i;
    for (i = 0; i < nops; i++) {
        if (ops[i].op == 1) {
            if (table_put(s->recs, &s->nrec, ops[i].key, ops[i].val, ops[i].len) < 0)
                return -DB_ECORRUPT;
        } else {
            table_del(s->recs, &s->nrec, ops[i].key);
        }
    }
    return 0;
}

static int recover(Store *s) {
    size_t off = DB_HEADER_BYTES;
    Staged pending[DB_MAX_OPS];
    int np = 0;
    uint32_t pend_txn = 0;
    uint32_t max_txn = 0;

    while (off + DB_ENTRY_BYTES <= s->image_len) {
        const unsigned char *e = s->image + off;
        uint32_t txn, key;
        unsigned op, vlen;

        if (entry_zero(e)) break;
        if (rd32(e + 36) != entry_sum(e)) break;
        txn = rd32(e);
        op = e[4];
        vlen = e[5];
        key = rd32(e + 8);
        if (txn == 0) break;
        if (op < 1 || op > 3) break;
        if (op == 1 && vlen > DB_MAX_VAL) break;
        if (op != 1 && vlen != 0) break;

        if (txn > max_txn) max_txn = txn;

        if (op == 3) {
            if (np > 0) {
                if (pend_txn != txn) break; /* malformed interleaving */
                if (apply_ops(s, pending, np) < 0) return -DB_ECORRUPT;
                np = 0;
                pend_txn = 0;
            }
            if (txn > s->seq) s->seq = txn;
        } else {
            if (np > 0 && pend_txn != txn) {
                np = 0; /* discard an unterminated transaction */
            }
            if (np >= DB_MAX_OPS) break;
            pending[np].op = (uint8_t)op;
            pending[np].key = key;
            pending[np].len = (uint8_t)vlen;
            memset(pending[np].val, 0, DB_MAX_VAL);
            if (op == 1 && vlen > 0) memcpy(pending[np].val, e + 12, vlen);
            np++;
            pend_txn = txn;
        }
        off += DB_ENTRY_BYTES;
    }

    s->used = off;
    s->next_txn = s->seq + 1u; /* variant: ignores an uncommitted tail */
    if (s->next_txn == 0) s->next_txn = 1;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    Store *s;
    int fresh;

    if (d == NULL || image == NULL || image_len < DB_HEADER_BYTES)
        return -DB_EINVAL;
    s = state(d);
    if (s->open) return -DB_EINVAL;

    memset(s, 0, sizeof *s);
    s->image = image;
    s->image_len = image_len;

    fresh = 1;
    for (size_t i = 0; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0) {
            fresh = 0;
            break;
        }
    }

    if (fresh) {
        memset(image, 0, image_len);
        write_header(image);
        s->used = DB_HEADER_BYTES;
        s->next_txn = 1;
    } else {
        if (image[0] != DB_MAGIC0 || image[1] != DB_MAGIC1 ||
            image[2] != DB_MAGIC2 || image[3] != DB_MAGIC3 ||
            rd16(image + 4) != DB_VERSION) {
            return -DB_ECORRUPT;
        }
        if (recover(s) < 0) return -DB_ECORRUPT;
    }

    s->open = 1;
    s->active = 0;
    return 0;
}

int db_close(db *d) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open) return -DB_EINVAL;
    s->active = 0;
    s->nops = 0;
    s->open = 0;
    return 0;
}

int db_begin(db *d) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open || s->active) return -DB_EINVAL;
    s->active = 1;
    s->nops = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open || !s->active) return -DB_EINVAL;
    if (len > DB_MAX_VAL) return -DB_EINVAL;
    if (len > 0 && val == NULL) return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS) return -DB_EFULL;
    s->ops[s->nops].op = 1;
    s->ops[s->nops].key = key;
    s->ops[s->nops].len = (uint8_t)len;
    memset(s->ops[s->nops].val, 0, DB_MAX_VAL);
    if (len > 0) memcpy(s->ops[s->nops].val, val, len);
    s->nops++;
    return 0;
}

int db_del(db *d, uint32_t key) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open || !s->active) return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS) return -DB_EFULL;
    s->ops[s->nops].op = 2;
    s->ops[s->nops].key = key;
    s->ops[s->nops].len = 0;
    memset(s->ops[s->nops].val, 0, DB_MAX_VAL);
    s->nops++;
    return 0;
}

static long deliver(const Rec *r, unsigned char *out, size_t out_cap,
                    size_t *out_len) {
    if (*out_len > 0) return -DB_EINVAL;
    if (r->len > out_cap) return -DB_EINVAL;
    if (r->len > 0 && out == NULL) return -DB_EINVAL;
    if (r->len > 0) memcpy(out, r->val, r->len);
    *out_len = r->len;
    return (long)r->len;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len) {
    Store *s;
    int i;
    if (d == NULL || out_len == NULL) return -DB_EINVAL;
    s = state(d);
    *out_len = 0;
    if (!s->open) return -DB_EINVAL;

    for (i = s->nops - 1; i >= 0; i--) {
        if (s->ops[i].key == key) {
            Rec r;
            if (s->ops[i].op == 2) return -DB_ENOENT;
            r.key = key;
            r.len = s->ops[i].len;
            r.present = 1;
            memcpy(r.val, s->ops[i].val, DB_MAX_VAL);
            return deliver(&r, out, out_cap, out_len);
        }
    }

    i = find_rec(s, key);
    if (i < 0) return -DB_ENOENT;
    return deliver(&s->recs[i], out, out_cap, out_len);
}

long db_count(db *d) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open) return -DB_EINVAL;
    return s->nrec;
}

long db_seq(db *d) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open) return -DB_EINVAL;
    return s->seq;
}

long db_commit(db *d) {
    Store *s;
    Rec sim[DB_MAX_RECORDS];
    int sim_n;
    int i;
    size_t need;

    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open || !s->active) return -DB_EINVAL;

    sim_n = s->nrec;
    memcpy(sim, s->recs, sizeof(Rec) * (size_t)sim_n);
    for (i = 0; i < s->nops; i++) {
        if (s->ops[i].op == 1) {
            if (table_put(sim, &sim_n, s->ops[i].key, s->ops[i].val,
                          s->ops[i].len) < 0)
                return -DB_EFULL;
        } else {
            table_del(sim, &sim_n, s->ops[i].key);
        }
    }

    need = (size_t)(s->nops + 1) * DB_ENTRY_BYTES;
    if (s->used > s->image_len || need > s->image_len - s->used)
        return -DB_ENOSPC;

    for (i = 0; i < s->nops; i++) {
        write_entry(s->image + s->used, s->next_txn, s->ops[i].op, s->ops[i].key,
                    s->ops[i].val, s->ops[i].len);
        s->used += DB_ENTRY_BYTES;
    }
    write_entry(s->image + s->used, s->next_txn, 3, 0, NULL, 0);
    s->used += DB_ENTRY_BYTES;

    (void)apply_ops(s, s->ops, s->nops);
    s->seq = s->next_txn;
    s->next_txn++;
    if (s->next_txn == 0) s->next_txn = 1;
    s->active = 0;
    s->nops = 0;
    return (long)s->seq;
}

int db_rollback(db *d) {
    Store *s;
    if (d == NULL) return -DB_EINVAL;
    s = state(d);
    if (!s->open || !s->active) return -DB_EINVAL;
    s->active = 0;
    s->nops = 0;
    return 0;
}
