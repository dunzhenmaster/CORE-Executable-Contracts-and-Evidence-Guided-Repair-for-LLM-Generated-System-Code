#include <string.h>

#include "db.h"

/*
 * Implementation of the tiny transactional key/value store described in db.h.
 * No allocation, threads, signals, or host I/O: all state lives in the caller's
 * db.opaque buffer and in the caller's image.
 */

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

typedef struct {
    unsigned char *image;
    size_t         image_len;
    int            opened;
    int            in_tx;
    uint32_t       seq;       /* last committed transaction id */
    size_t         log_end;   /* byte offset of next free log slot */

    struct {
        uint32_t      key;
        int           used;
        size_t        len;
        unsigned char val[DB_MAX_VAL];
    } rec[DB_MAX_RECORDS];

    struct {
        int           op;
        uint32_t      key;
        size_t        len;
        unsigned char val[DB_MAX_VAL];
    } stage[DB_MAX_OPS];
    int nstage;
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "db_state exceeds DB_STATE_BYTES");

static db_state *S(db *d)
{
    return (db_state *)d->opaque;
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v);
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static int find_rec(db_state *s, uint32_t key)
{
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (s->rec[i].used && s->rec[i].key == key)
            return i;
    }
    return -1;
}

/* Latest staged op for key, or -1. */
static int find_stage(db_state *s, uint32_t key)
{
    for (int i = s->nstage - 1; i >= 0; i--) {
        if (s->stage[i].key == key)
            return i;
    }
    return -1;
}

/* Whether the key is live (visible) given committed table + staged writes. */
static int key_live(db_state *s, uint32_t key)
{
    int i = find_stage(s, key);
    if (i >= 0)
        return s->stage[i].op == OP_PUT;
    return find_rec(s, key) >= 0;
}

/* Number of keys visible once the staged operations are applied. */
static int live_count(db_state *s)
{
    int n = 0;

    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (s->rec[i].used && key_live(s, s->rec[i].key))
            n++;
    }
    for (int i = 0; i < s->nstage; i++) {
        if (s->stage[i].op != OP_PUT)
            continue;
        if (find_rec(s, s->stage[i].key) >= 0)
            continue; /* counted via the committed table path */
        int seen = 0;
        for (int j = 0; j < i; j++) {
            if (s->stage[j].key == s->stage[i].key) {
                seen = 1;
                break;
            }
        }
        if (!seen && key_live(s, s->stage[i].key))
            n++;
    }
    return n;
}

static void write_entry(unsigned char *e, uint32_t tx, int op,
                        uint32_t key, const unsigned char *val, size_t len)
{
    uint32_t cs = 0;

    memset(e, 0, DB_ENTRY_BYTES);
    put32(e + 0, tx);
    e[4] = (unsigned char)op;
    e[5] = (unsigned char)len;
    put32(e + 8, key);
    if (val != NULL && len > 0)
        memcpy(e + 12, val, len);
    for (int i = 0; i < 36; i++)
        cs += e[i];
    put32(e + 36, cs);
}

static int entry_valid(const unsigned char *e)
{
    uint32_t cs = 0;
    int op = e[4];
    size_t vlen = e[5];

    if (e[6] != 0 || e[7] != 0)
        return 0;
    for (int i = 40; i < DB_ENTRY_BYTES; i++) {
        if (e[i] != 0)
            return 0;
    }
    for (int i = 0; i < 36; i++)
        cs += e[i];
    if (cs != get32(e + 36))
        return 0;
    if (op != OP_PUT && op != OP_DEL && op != OP_COMMIT)
        return 0;
    if (op == OP_PUT) {
        if (vlen > DB_MAX_VAL)
            return 0;
    } else if (vlen != 0) {
        return 0;
    }
    return 1;
}

static int apply_op(db_state *s, int op, uint32_t key,
                    const unsigned char *val, size_t len)
{
    if (op == OP_PUT) {
        int i = find_rec(s, key);
        if (i < 0) {
            for (i = 0; i < DB_MAX_RECORDS; i++) {
                if (!s->rec[i].used)
                    break;
            }
            if (i == DB_MAX_RECORDS)
                return -DB_EFULL;
            s->rec[i].used = 1;
            s->rec[i].key = key;
        }
        s->rec[i].len = len;
        if (len > 0)
            memcpy(s->rec[i].val, val, len);
        return 0;
    }
    /* delete */
    int i = find_rec(s, key);
    if (i >= 0)
        s->rec[i].used = 0;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state *s;
    size_t off;
    uint32_t cur_tx = 0;
    int tx_open = 0;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    memset(d->opaque, 0, sizeof d->opaque);
    s = S(d);
    s->image = image;
    s->image_len = image_len;

    /* All-zero image: brand new database. */
    {
        int all_zero = 1;
        for (size_t i = 0; i < DB_IMAGE_BYTES; i++) {
            if (image[i] != 0) {
                all_zero = 0;
                break;
            }
        }
        if (all_zero) {
            image[0] = 'K';
            image[1] = 'V';
            image[2] = 'D';
            image[3] = 'B';
            image[4] = 1; /* version 1, little-endian; image[5] already 0 */
            s->opened = 1;
            s->log_end = DB_HEADER_BYTES;
            return 0;
        }
    }

    /* Validate header. */
    if (image[0] != 'K' || image[1] != 'V' ||
        image[2] != 'D' || image[3] != 'B')
        return -DB_ECORRUPT;
    if (get32(image + 4) != 1u)
        return -DB_ECORRUPT;
    for (int i = 6; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0)
            return -DB_ECORRUPT;
    }

    off = DB_HEADER_BYTES;
    while (off + DB_ENTRY_BYTES <= DB_IMAGE_BYTES) {
        unsigned char *e = image + off;
        int zero = 1;

        for (int i = 0; i < DB_ENTRY_BYTES; i++) {
            if (e[i] != 0) {
                zero = 0;
                break;
            }
        }
        if (zero) {
            /* End of log: everything after it must also be zero. */
            for (size_t j = off; j < DB_IMAGE_BYTES; j++) {
                if (image[j] != 0)
                    return -DB_ECORRUPT;
            }
            break;
        }

        if (!entry_valid(e))
            return -DB_ECORRUPT;

        uint32_t tx = get32(e + 0);
        int op = e[4];
        size_t vlen = e[5];
        uint32_t key = get32(e + 8);

        if (tx == 0)
            return -DB_ECORRUPT;

        if (!tx_open) {
            if (tx != cur_tx + 1)
                return -DB_ECORRUPT;
            cur_tx = tx;
            tx_open = 1;
        } else if (tx != cur_tx) {
            return -DB_ECORRUPT;
        }

        if (op == OP_COMMIT) {
            tx_open = 0;
            s->seq = tx;
        } else {
            int rc = apply_op(s, op, key, e + 12, vlen);
            if (rc != 0)
                return -DB_ECORRUPT;
        }

        off += DB_ENTRY_BYTES;
    }

    /* A partial transaction at the tail of the log is corruption. */
    if (tx_open)
        return -DB_ECORRUPT;

    s->log_end = off;
    s->opened = 1;
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    memset(d->opaque, 0, sizeof d->opaque);
    return 0;
}

int db_begin(db *d)
{
    db_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened)
        return -DB_EINVAL;
    if (s->in_tx)
        return -DB_EINVAL;

    s->in_tx = 1;
    s->nstage = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL || (len > 0 && val == NULL))
        return -DB_EINVAL;
    if (s->nstage >= DB_MAX_OPS)
        return -DB_EFULL;
    /* Reject early if applying the stage would overflow the table. */
    if (!key_live(s, key) && live_count(s) >= DB_MAX_RECORDS)
        return -DB_EFULL;

    s->stage[s->nstage].op = OP_PUT;
    s->stage[s->nstage].key = key;
    s->stage[s->nstage].len = len;
    if (len > 0)
        memcpy(s->stage[s->nstage].val, val, len);
    s->nstage++;
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;
    if (s->nstage >= DB_MAX_OPS)
        return -DB_EFULL;

    s->stage[s->nstage].op = OP_DEL;
    s->stage[s->nstage].key = key;
    s->stage[s->nstage].len = 0;
    s->nstage++;
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state *s;
    const unsigned char *src;
    size_t len;

    if (d == NULL || out_len == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened)
        return -DB_EINVAL;

    *out_len = 0;

    if (s->in_tx) {
        int i = find_stage(s, key);
        if (i >= 0) {
            if (s->stage[i].op == OP_DEL)
                return -DB_ENOENT;
            src = s->stage[i].val;
            len = s->stage[i].len;
            goto deliver;
        }
    }

    {
        int i = find_rec(s, key);
        if (i < 0)
            return -DB_ENOENT;
        src = s->rec[i].val;
        len = s->rec[i].len;
    }

deliver:
    *out_len = len;
    if (len > 0 && (out == NULL || out_cap < len))
        return -DB_EINVAL;
    if (len > 0)
        memcpy(out, src, len);
    return (long)len;
}

long db_count(db *d)
{
    db_state *s;
    long n = 0;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened)
        return -DB_EINVAL;

    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (s->rec[i].used)
            n++;
    }
    return n;
}

long db_seq(db *d)
{
    db_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened)
        return -DB_EINVAL;
    return (long)s->seq;
}

long db_commit(db *d)
{
    db_state *s;
    uint32_t tx;
    size_t need;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;

    /* Every transaction (even an empty one) ends with a commit entry. */
    need = (size_t)(s->nstage + 1) * DB_ENTRY_BYTES;
    if (s->log_end + need > DB_IMAGE_BYTES)
        return -DB_ENOSPC;

    tx = s->seq + 1;
    for (int i = 0; i < s->nstage; i++) {
        write_entry(s->image + s->log_end, tx, s->stage[i].op,
                    s->stage[i].key, s->stage[i].val, s->stage[i].len);
        s->log_end += DB_ENTRY_BYTES;
    }
    write_entry(s->image + s->log_end, tx, OP_COMMIT, 0, NULL, 0);
    s->log_end += DB_ENTRY_BYTES;

    for (int i = 0; i < s->nstage; i++) {
        int rc = apply_op(s, s->stage[i].op, s->stage[i].key,
                          s->stage[i].val, s->stage[i].len);
        if (rc != 0) {
            /* Defensive: db_put already guarantees the table has room. */
            s->in_tx = 0;
            s->nstage = 0;
            return rc;
        }
    }

    s->seq = tx;
    s->in_tx = 0;
    s->nstage = 0;
    return (long)tx;
}

int db_rollback(db *d)
{
    db_state *s;

    if (d == NULL)
        return -DB_EINVAL;
    s = S(d);
    if (!s->opened || !s->in_tx)
        return -DB_EINVAL;

    s->in_tx = 0;
    s->nstage = 0;
    return 0;
}
