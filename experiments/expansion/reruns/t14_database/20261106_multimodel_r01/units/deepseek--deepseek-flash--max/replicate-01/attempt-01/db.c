#include "db.h"

#include <string.h>

#define DB_STATE_MAGIC 0x4244564Bu  /* "KVDB" little-endian, private to db.c */

#define DB_OP_PUT    1u
#define DB_OP_DEL    2u
#define DB_OP_COMMIT 3u

/* In-memory committed record. */
typedef struct {
    uint32_t key;
    uint8_t len;
    uint8_t pad[3];
    unsigned char val[DB_MAX_VAL];
} kv_record;

/* Staged operation. */
typedef struct {
    uint32_t key;
    uint8_t op;
    uint8_t len;
    uint8_t pad[2];
    unsigned char val[DB_MAX_VAL];
} kv_op;

/* Private state placed inside db::opaque. */
typedef struct {
    uint32_t magic;
    uint32_t seq;          /* last committed transaction id, 0 if none */
    unsigned char *image;
    size_t image_len;
    size_t capacity;       /* number of usable log entry slots */
    size_t nent;           /* number of committed log entries in use */
    uint32_t nrec;         /* number of committed records */
    uint8_t open;
    uint8_t txn;
    uint8_t nops;
    uint8_t pad;
    kv_record recs[DB_MAX_RECORDS];
    kv_op ops[DB_MAX_OPS];
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES,
               "db_state must fit in db::opaque");

static void put_u32le(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static uint16_t get_u16le(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32le(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t entry_sum(const unsigned char *e) {
    uint32_t sum = 0;
    int i;
    for (i = 0; i < 36; ++i) {
        sum += (uint32_t)e[i];
    }
    return sum;
}

static int all_zero(const unsigned char *p, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i) {
        if (p[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static db_state *state_of(db *d) {
    return (db_state *)(void *)d;
}

static db_state *live_state(db *d) {
    db_state *s;
    if (d == NULL) {
        return NULL;
    }
    s = state_of(d);
    if (s->magic != DB_STATE_MAGIC || !s->open) {
        return NULL;
    }
    return s;
}

/* ----- committed table operations ------------------------------------- */

static int rec_find(const kv_record *recs, uint32_t n, uint32_t key) {
    uint32_t i;
    for (i = 0; i < n; ++i) {
        if (recs[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static int table_put(kv_record *recs, uint32_t *n, uint32_t key,
                     const unsigned char *val, uint8_t len) {
    int idx = rec_find(recs, *n, key);
    kv_record *r;

    if (idx >= 0) {
        r = &recs[idx];
    } else {
        if (*n >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
        r = &recs[*n];
        r->key = key;
        *n = *n + 1;
    }
    r->len = len;
    if (len != 0) {
        memcpy(r->val, val, (size_t)len);
    }
    if ((size_t)len < DB_MAX_VAL) {
        memset(r->val + len, 0, (size_t)(DB_MAX_VAL - len));
    }
    return 0;
}

static void table_del(kv_record *recs, uint32_t *n, uint32_t key) {
    int idx = rec_find(recs, *n, key);
    uint32_t i;

    if (idx < 0) {
        return;
    }
    for (i = (uint32_t)idx + 1; i < *n; ++i) {
        recs[i - 1] = recs[i];
    }
    *n = *n - 1;
    memset(&recs[*n], 0, sizeof(kv_record));
}

static int apply_ops(kv_record *recs, uint32_t *n,
                     const kv_op *ops, uint32_t nops) {
    uint32_t i;
    for (i = 0; i < nops; ++i) {
        if (ops[i].op == DB_OP_PUT) {
            int rc = table_put(recs, n, ops[i].key, ops[i].val, ops[i].len);
            if (rc != 0) {
                return rc;
            }
        } else if (ops[i].op == DB_OP_DEL) {
            table_del(recs, n, ops[i].key);
        } else {
            return -DB_ECORRUPT;
        }
    }
    return 0;
}

/* ----- log encoding --------------------------------------------------- */

static void write_entry(unsigned char *e, uint32_t txid, uint8_t op,
                        uint8_t len, uint32_t key,
                        const unsigned char *val) {
    memset(e, 0, DB_ENTRY_BYTES);
    put_u32le(e, txid);
    e[4] = op;
    e[5] = len;
    put_u32le(e + 8, key);
    if (op == DB_OP_PUT && len != 0) {
        memcpy(e + 12, val, (size_t)len);
    }
    put_u32le(e + 36, entry_sum(e));
}

/* ----- recovery ------------------------------------------------------- */

static int load_image(db_state *s) {
    size_t cap = s->capacity;
    size_t committed_off = DB_HEADER_BYTES;
    size_t i;
    uint32_t last_tx = 0;
    uint32_t txid = 0;
    uint32_t pending = 0;
    int txn_open = 0;

    for (i = 0; i < cap; ++i) {
        const unsigned char *e = s->image + DB_HEADER_BYTES + i * DB_ENTRY_BYTES;
        uint32_t t;
        uint8_t op;
        uint8_t len;
        uint32_t key;

        if (all_zero(e, DB_ENTRY_BYTES)) {
            size_t rest = (cap - i) * DB_ENTRY_BYTES;
            if (!all_zero(e, rest)) {
                return -DB_ECORRUPT;
            }
            break;
        }
        if (entry_sum(e) != get_u32le(e + 36)) {
            return -DB_ECORRUPT;
        }
        if (e[6] != 0 || e[7] != 0) {
            return -DB_ECORRUPT;
        }
        if (!all_zero(e + 40, 8)) {
            return -DB_ECORRUPT;
        }

        t = get_u32le(e);
        op = e[4];
        len = e[5];
        key = get_u32le(e + 8);

        if (t == 0) {
            return -DB_ECORRUPT;
        }
        if (op == DB_OP_PUT) {
            if (len > DB_MAX_VAL) {
                return -DB_ECORRUPT;
            }
            if (!all_zero(e + 12 + len, (size_t)(DB_MAX_VAL - len))) {
                return -DB_ECORRUPT;
            }
        } else if (op == DB_OP_DEL || op == DB_OP_COMMIT) {
            if (len != 0) {
                return -DB_ECORRUPT;
            }
            if (!all_zero(e + 12, DB_MAX_VAL)) {
                return -DB_ECORRUPT;
            }
        } else {
            return -DB_ECORRUPT;
        }

        if (op == DB_OP_COMMIT) {
            if (txn_open) {
                if (t != txid) {
                    return -DB_ECORRUPT;
                }
            } else if (t <= last_tx) {
                return -DB_ECORRUPT;
            }
            if (apply_ops(s->recs, &s->nrec, s->ops, pending) != 0) {
                return -DB_ECORRUPT;
            }
            last_tx = t;
            txn_open = 0;
            pending = 0;
            committed_off = DB_HEADER_BYTES + (i + 1) * DB_ENTRY_BYTES;
        } else {
            if (!txn_open) {
                if (t <= last_tx) {
                    return -DB_ECORRUPT;
                }
                txn_open = 1;
                txid = t;
                pending = 0;
            } else if (t != txid) {
                return -DB_ECORRUPT;
            }
            if (pending >= DB_MAX_OPS) {
                return -DB_ECORRUPT;
            }
            {
                kv_op *o = &s->ops[pending];
                o->key = key;
                o->op = op;
                o->len = len;
                memset(o->val, 0, DB_MAX_VAL);
                if (len != 0) {
                    memcpy(o->val, e + 12, (size_t)len);
                }
            }
            pending = pending + 1;
        }
    }

    /* A trailing uncommitted transaction is discarded (never applied). */
    s->seq = last_tx;
    s->nent = (committed_off - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    s->nops = 0;
    s->txn = 0;

    /* Drop any uncommitted log tail so future commits append cleanly. */
    for (i = committed_off; i < s->image_len; ++i) {
        s->image[i] = 0;
    }
    return 0;
}

/* ----- public API ----------------------------------------------------- */

int db_open(db *d, unsigned char *image, size_t image_len) {
    db_state *s;

    if (d == NULL) {
        return -DB_EINVAL;
    }
    s = state_of(d);
    memset(s, 0, sizeof(*s));
    if (image == NULL || image_len < DB_HEADER_BYTES) {
        return -DB_EINVAL;
    }

    s->image = image;
    s->image_len = image_len;
    s->capacity = (image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES;

    if (all_zero(image, image_len)) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        image[4] = 1;
        image[5] = 0;
        s->magic = DB_STATE_MAGIC;
        s->open = 1;
        return 0;
    }

    if (memcmp(image, "KVDB", 4) != 0 ||
        get_u16le(image + 4) != 1 ||
        !all_zero(image + 6, 10)) {
        return -DB_ECORRUPT;
    }
    if (load_image(s) != 0) {
        return -DB_ECORRUPT;
    }
    s->magic = DB_STATE_MAGIC;
    s->open = 1;
    return 0;
}

int db_close(db *d) {
    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(state_of(d), 0, sizeof(db_state));
    return 0;
}

int db_begin(db *d) {
    db_state *s = live_state(d);

    if (s == NULL) {
        return -DB_EINVAL;
    }
    if (s->txn) {
        return -DB_EINVAL;
    }
    s->txn = 1;
    s->nops = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state *s = live_state(d);
    kv_op *o;

    if (s == NULL || !s->txn) {
        return -DB_EINVAL;
    }
    if (len > DB_MAX_VAL || (val == NULL && len != 0)) {
        return -DB_EINVAL;
    }
    if (s->nops >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    o = &s->ops[s->nops];
    o->key = key;
    o->op = DB_OP_PUT;
    o->len = (uint8_t)len;
    memset(o->val, 0, DB_MAX_VAL);
    if (len != 0) {
        memcpy(o->val, val, len);
    }
    s->nops = (uint8_t)(s->nops + 1);
    return 0;
}

int db_del(db *d, uint32_t key) {
    db_state *s = live_state(d);
    kv_op *o;

    if (s == NULL || !s->txn) {
        return -DB_EINVAL;
    }
    if (s->nops >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    o = &s->ops[s->nops];
    o->key = key;
    o->op = DB_OP_DEL;
    o->len = 0;
    memset(o->val, 0, DB_MAX_VAL);
    s->nops = (uint8_t)(s->nops + 1);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len) {
    db_state *s = live_state(d);
    size_t len;
    int i;

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (s == NULL || out_len == NULL) {
        return -DB_EINVAL;
    }
    if (out == NULL && out_cap != 0) {
        return -DB_EINVAL;
    }

    if (s->txn) {
        for (i = (int)s->nops - 1; i >= 0; --i) {
            if (s->ops[i].key != key) {
                continue;
            }
            if (s->ops[i].op == DB_OP_DEL) {
                return -DB_ENOENT;
            }
            len = (size_t)s->ops[i].len;
            if (out != NULL && out_cap != 0 && len != 0) {
                size_t n = len < out_cap ? len : out_cap;
                memcpy(out, s->ops[i].val, n);
            }
            *out_len = len;
            return (long)len;
        }
    }

    for (i = 0; i < (int)s->nrec; ++i) {
        if (s->recs[i].key != key) {
            continue;
        }
        len = (size_t)s->recs[i].len;
        if (out != NULL && out_cap != 0 && len != 0) {
            size_t n = len < out_cap ? len : out_cap;
            memcpy(out, s->recs[i].val, n);
        }
        *out_len = len;
        return (long)len;
    }
    return -DB_ENOENT;
}

long db_count(db *d) {
    db_state *s = live_state(d);

    if (s == NULL) {
        return -DB_EINVAL;
    }
    return (long)s->nrec;
}

long db_seq(db *d) {
    db_state *s = live_state(d);

    if (s == NULL) {
        return -DB_EINVAL;
    }
    return (long)s->seq;
}

long db_commit(db *d) {
    db_state *s = live_state(d);
    kv_record tmp[DB_MAX_RECORDS];
    uint32_t tn;
    uint32_t next;
    size_t off;
    uint8_t i;
    int rc;

    if (s == NULL || !s->txn) {
        return -DB_EINVAL;
    }

    /* Work out the resulting table on a private copy first. */
    tn = s->nrec;
    if (tn != 0) {
        memcpy(tmp, s->recs, sizeof(kv_record) * (size_t)tn);
    }
    rc = apply_ops(tmp, &tn, s->ops, (uint32_t)s->nops);
    if (rc != 0) {
        return rc;  /* -DB_EFULL; image and transaction untouched */
    }

    /* Check log space before touching the image. */
    if (s->nent + (size_t)s->nops + 1 > s->capacity) {
        return -DB_ENOSPC;
    }

    next = s->seq + 1;
    off = DB_HEADER_BYTES + s->nent * DB_ENTRY_BYTES;
    for (i = 0; i < s->nops; ++i) {
        write_entry(s->image + off, next, s->ops[i].op, s->ops[i].len,
                    s->ops[i].key, s->ops[i].val);
        off += DB_ENTRY_BYTES;
    }
    write_entry(s->image + off, next, DB_OP_COMMIT, 0, 0, NULL);
    off += DB_ENTRY_BYTES;

    if (tn != 0) {
        memcpy(s->recs, tmp, sizeof(kv_record) * (size_t)tn);
    }
    if (tn < DB_MAX_RECORDS) {
        memset(&s->recs[tn], 0,
               sizeof(kv_record) * (size_t)(DB_MAX_RECORDS - tn));
    }
    s->nrec = tn;
    s->nent = (off - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    s->seq = next;
    s->txn = 0;
    s->nops = 0;
    return (long)next;
}

int db_rollback(db *d) {
    db_state *s = live_state(d);

    if (s == NULL || !s->txn) {
        return -DB_EINVAL;
    }
    s->txn = 0;
    s->nops = 0;
    return 0;
}
