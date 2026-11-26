#include "db.h"

#include <string.h>

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

#define DB_MAX_ENTRIES ((DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES)

struct rec {
    uint32_t key;
    int used;
    size_t len;
    unsigned char val[DB_MAX_VAL];
};

struct staged_op {
    int op;                 /* OP_PUT or OP_DEL */
    uint32_t key;
    size_t len;
    unsigned char val[DB_MAX_VAL];
};

struct state {
    unsigned char *image;
    size_t image_len;
    int open;
    int tx_active;
    uint32_t seq;
    size_t log_entries;     /* entries currently appended in the image */
    size_t nrec;
    struct rec recs[DB_MAX_RECORDS];
    size_t nops;
    struct staged_op ops[DB_MAX_OPS];
};

_Static_assert(sizeof(struct state) <= DB_STATE_BYTES,
               "private state does not fit in db.opaque");

static struct state *S(db *d) { return (struct state *)d->opaque; }

static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int rec_find(const struct rec *recs, uint32_t key) {
    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (recs[i].used && recs[i].key == key)
            return (int)i;
    }
    return -1;
}

/* Apply a put to a table. Returns 0, -DB_EFULL if a new key has no free slot. */
static int table_put(struct rec *recs, size_t *nrec, uint32_t key,
                     const unsigned char *val, size_t len) {
    int idx = rec_find(recs, key);
    if (idx >= 0) {
        recs[idx].len = len;
        memcpy(recs[idx].val, val, len);
        return 0;
    }
    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (!recs[i].used) {
            recs[i].used = 1;
            recs[i].key = key;
            recs[i].len = len;
            memcpy(recs[i].val, val, len);
            (*nrec)++;
            return 0;
        }
    }
    return -DB_EFULL;
}

static void table_del(struct rec *recs, size_t *nrec, uint32_t key) {
    int idx = rec_find(recs, key);
    if (idx >= 0) {
        memset(&recs[idx], 0, sizeof recs[idx]);
        (*nrec)--;
    }
}

static void write_entry(unsigned char *e, uint32_t tx, unsigned char op,
                        uint32_t key, const unsigned char *val, size_t len) {
    memset(e, 0, DB_ENTRY_BYTES);
    put32(e + 0, tx);
    e[4] = op;
    e[5] = (unsigned char)len;
    /* e[6], e[7] reserved zero */
    put32(e + 8, key);
    if (len)
        memcpy(e + 12, val, len);
    uint32_t cksum = 0;
    for (int i = 0; i < 36; i++)
        cksum += e[i];
    put32(e + 36, cksum);
    /* e[40..47] reserved zero */
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    if (!d || !image || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    struct state *s = S(d);
    memset(s, 0, sizeof *s);
    s->image = image;
    s->image_len = image_len;

    int all_zero = 1;
    for (size_t i = 0; i < DB_IMAGE_BYTES; i++) {
        if (image[i]) {
            all_zero = 0;
            break;
        }
    }

    if (all_zero) {
        /* Fresh image: install the header. */
        memcpy(image, "KVDB", 4);
        image[4] = 1;  /* version 1, little-endian uint16 */
        image[5] = 0;
        /* bytes 6..15 stay zero */
    } else {
        if (memcmp(image, "KVDB", 4) != 0)
            return -DB_ECORRUPT;
        if (image[4] != 1 || image[5] != 0)
            return -DB_ECORRUPT;
        for (int i = 6; i < DB_HEADER_BYTES; i++) {
            if (image[i])
                return -DB_ECORRUPT;
        }
    }

    /* Rebuild the table from the committed log. */
    uint32_t expected_tx = 1;
    uint32_t cur_tx = 0;
    int in_tx = 0;
    size_t used = 0;

    for (size_t i = 0; i < DB_MAX_ENTRIES; i++) {
        unsigned char *e = image + DB_HEADER_BYTES + DB_ENTRY_BYTES * i;

        int entry_zero = 1;
        for (int k = 0; k < DB_ENTRY_BYTES; k++) {
            if (e[k]) {
                entry_zero = 0;
                break;
            }
        }
        if (entry_zero)
            break;  /* end of appended log */

        uint32_t tx = get32(e + 0);
        unsigned char op = e[4];
        unsigned char vlen = e[5];

        if (tx < 1)
            return -DB_ECORRUPT;
        if (e[6] != 0 || e[7] != 0)
            return -DB_ECORRUPT;
        for (int k = 40; k < DB_ENTRY_BYTES; k++) {
            if (e[k])
                return -DB_ECORRUPT;
        }
        uint32_t cksum = 0;
        for (int k = 0; k < 36; k++)
            cksum += e[k];
        if (cksum != get32(e + 36))
            return -DB_ECORRUPT;

        if (op == OP_PUT) {
            if (vlen > DB_MAX_VAL)
                return -DB_ECORRUPT;
        } else if (op == OP_DEL || op == OP_COMMIT) {
            if (vlen != 0)
                return -DB_ECORRUPT;
        } else {
            return -DB_ECORRUPT;
        }

        if (op == OP_COMMIT) {
            if (in_tx) {
                if (tx != cur_tx)
                    return -DB_ECORRUPT;
            } else {
                /* Permit a commit-only (empty) transaction. */
                if (tx != expected_tx)
                    return -DB_ECORRUPT;
            }
            in_tx = 0;
            expected_tx = tx + 1;
            s->seq = tx;
        } else {
            if (!in_tx) {
                if (tx != expected_tx)
                    return -DB_ECORRUPT;
                in_tx = 1;
                cur_tx = tx;
            } else if (tx != cur_tx) {
                return -DB_ECORRUPT;
            }
            uint32_t key = get32(e + 8);
            if (op == OP_PUT) {
                int rc = table_put(s->recs, &s->nrec, key, e + 12, vlen);
                if (rc)
                    return -DB_ECORRUPT;
            } else {
                table_del(s->recs, &s->nrec, key);
            }
        }
        used = i + 1;
    }

    if (in_tx)
        return -DB_ECORRUPT;  /* uncommitted tail */

    s->log_entries = used;
    s->open = 1;
    return 0;
}

int db_close(db *d) {
    if (!d)
        return -DB_EINVAL;
    memset(S(d), 0, sizeof(struct state));
    return 0;
}

int db_begin(db *d) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    if (s->tx_active)
        return -DB_EINVAL;
    s->nops = 0;
    s->tx_active = 1;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open || !s->tx_active)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL)
        return -DB_EINVAL;
    if (len && !val)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct staged_op *o = &s->ops[s->nops++];
    o->op = OP_PUT;
    o->key = key;
    o->len = len;
    if (len)
        memcpy(o->val, val, len);
    return 0;
}

int db_del(db *d, uint32_t key) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open || !s->tx_active)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct staged_op *o = &s->ops[s->nops++];
    o->op = OP_DEL;
    o->key = key;
    o->len = 0;
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len) {
    if (!d || !out_len)
        return -DB_EINVAL;
    *out_len = 0;

    struct state *s = S(d);
    if (!s->open || !out)
        return -DB_EINVAL;

    /* Staged writes take precedence: scan newest staged op first. */
    if (s->tx_active) {
        for (long i = (long)s->nops - 1; i >= 0; i--) {
            const struct staged_op *o = &s->ops[i];
            if (o->key != key)
                continue;
            if (o->op == OP_DEL)
                return -DB_ENOENT;
            if (out_cap < o->len)
                return -DB_EINVAL;
            memcpy(out, o->val, o->len);
            *out_len = o->len;
            return (long)o->len;
        }
    }

    int idx = rec_find(s->recs, key);
    if (idx < 0)
        return -DB_ENOENT;
    if (out_cap < s->recs[idx].len)
        return -DB_EINVAL;
    memcpy(out, s->recs[idx].val, s->recs[idx].len);
    *out_len = s->recs[idx].len;
    return (long)s->recs[idx].len;
}

long db_count(db *d) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->nrec;
}

long db_seq(db *d) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->seq;
}

long db_commit(db *d) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open || !s->tx_active)
        return -DB_EINVAL;

    size_t need = s->nops + 1;  /* ops plus the commit marker */
    if (s->log_entries + need > DB_MAX_ENTRIES)
        return -DB_ENOSPC;

    /* Simulate against a scratch table to detect capacity overflow before
     * touching the image. */
    struct rec tmp[DB_MAX_RECORDS];
    size_t tmp_n = s->nrec;
    memcpy(tmp, s->recs, sizeof tmp);
    for (size_t i = 0; i < s->nops; i++) {
        const struct staged_op *o = &s->ops[i];
        int rc;
        if (o->op == OP_PUT)
            rc = table_put(tmp, &tmp_n, o->key, o->val, o->len);
        else {
            table_del(tmp, &tmp_n, o->key);
            rc = 0;
        }
        if (rc)
            return rc;
    }

    uint32_t tx = s->seq + 1;

    /* Append log entries to the image. */
    for (size_t i = 0; i < s->nops; i++) {
        const struct staged_op *o = &s->ops[i];
        unsigned char *e = s->image + DB_HEADER_BYTES +
                           DB_ENTRY_BYTES * s->log_entries;
        write_entry(e, tx, (unsigned char)o->op, o->key, o->val, o->len);
        s->log_entries++;
    }
    {
        unsigned char *e = s->image + DB_HEADER_BYTES +
                           DB_ENTRY_BYTES * s->log_entries;
        write_entry(e, tx, OP_COMMIT, 0, NULL, 0);
        s->log_entries++;
    }

    /* Apply to the live table. */
    for (size_t i = 0; i < s->nops; i++) {
        const struct staged_op *o = &s->ops[i];
        if (o->op == OP_PUT)
            table_put(s->recs, &s->nrec, o->key, o->val, o->len);
        else
            table_del(s->recs, &s->nrec, o->key);
    }

    s->seq = tx;
    s->tx_active = 0;
    s->nops = 0;
    return (long)tx;
}

int db_rollback(db *d) {
    if (!d)
        return -DB_EINVAL;
    struct state *s = S(d);
    if (!s->open || !s->tx_active)
        return -DB_EINVAL;
    s->tx_active = 0;
    s->nops = 0;
    return 0;
}
