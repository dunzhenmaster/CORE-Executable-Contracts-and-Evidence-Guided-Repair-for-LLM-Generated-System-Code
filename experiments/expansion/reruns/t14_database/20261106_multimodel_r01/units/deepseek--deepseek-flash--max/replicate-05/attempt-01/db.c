#include "db.h"

#include <string.h>

#define DB_STATE_MAGIC 0x4b564442u

typedef struct {
    uint32_t key;
    unsigned char len;
    unsigned char val[DB_MAX_VAL];
} db_rec;

typedef struct {
    uint32_t key;
    unsigned char op; /* 1 = put, 2 = delete */
    unsigned char len;
    unsigned char val[DB_MAX_VAL];
} db_op;

typedef struct {
    uint32_t magic;
    uint32_t is_open;
    uint32_t active;
    uint32_t seq;
    uint32_t log_end;
    uint32_t nrecords;
    uint32_t nops;
    size_t image_len;
    unsigned char *image;
    db_rec table[DB_MAX_RECORDS];
    db_op staged[DB_MAX_OPS];
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "db state does not fit");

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

static uint32_t entry_sum(const unsigned char *e)
{
    uint32_t sum = 0;
    int i;

    for (i = 0; i < 36; ++i)
        sum += e[i];
    return sum;
}

static int entry_blank(const unsigned char *e)
{
    int i;

    for (i = 0; i < DB_ENTRY_BYTES; ++i)
        if (e[i] != 0)
            return 0;
    return 1;
}

static int entry_valid(const unsigned char *e)
{
    uint32_t tid = rd32(e);
    unsigned int op = e[4];
    unsigned int len = e[5];
    int i;

    if (tid == 0)
        return 0;
    if (e[6] != 0 || e[7] != 0)
        return 0;
    for (i = 40; i < DB_ENTRY_BYTES; ++i)
        if (e[i] != 0)
            return 0;

    if (op == 1) {
        if (len > DB_MAX_VAL)
            return 0;
    } else if (op == 2 || op == 3) {
        if (len != 0)
            return 0;
    } else {
        return 0;
    }

    /* Bytes past the value, up to the checksum, must be zero padding. */
    for (i = 12 + (int)len; i < 36; ++i)
        if (e[i] != 0)
            return 0;

    if (entry_sum(e) != rd32(e + 36))
        return 0;
    return 1;
}

static void entry_write(unsigned char *e, uint32_t tid, unsigned char op,
                        unsigned char len, uint32_t key,
                        const unsigned char *val)
{
    memset(e, 0, DB_ENTRY_BYTES);
    wr32(e, tid);
    e[4] = op;
    e[5] = len;
    wr32(e + 8, key);
    if (len != 0 && val != NULL)
        memcpy(e + 12, val, len);
    wr32(e + 36, entry_sum(e));
}

static int table_put(db_rec *tab, uint32_t *n, uint32_t key,
                     const unsigned char *val, unsigned int len)
{
    uint32_t i;

    for (i = 0; i < *n; ++i) {
        if (tab[i].key == key) {
            tab[i].len = (unsigned char)len;
            if (len != 0)
                memcpy(tab[i].val, val, len);
            return 1;
        }
    }
    if (*n >= DB_MAX_RECORDS)
        return 0;
    tab[*n].key = key;
    tab[*n].len = (unsigned char)len;
    if (len != 0)
        memcpy(tab[*n].val, val, len);
    *n += 1;
    return 1;
}

static void table_del(db_rec *tab, uint32_t *n, uint32_t key)
{
    uint32_t i, j;

    for (i = 0; i < *n; ++i) {
        if (tab[i].key == key) {
            for (j = i + 1; j < *n; ++j)
                tab[j - 1] = tab[j];
            *n -= 1;
            return;
        }
    }
}

static int state_load(const db *d, db_state *s)
{
    if (d == NULL)
        return -DB_EINVAL;
    memcpy(s, d->opaque, sizeof *s);
    if (s->magic != DB_STATE_MAGIC || !s->is_open)
        return -DB_EINVAL;
    return 0;
}

static void state_save(db *d, const db_state *s)
{
    memcpy(d->opaque, s, sizeof *s);
}

/* 1 = staged put, -1 = staged delete, 0 = nothing staged for key. */
static int staged_lookup(const db_state *s, uint32_t key,
                         const unsigned char **val, size_t *len)
{
    uint32_t i;

    if (!s->active)
        return 0;
    for (i = s->nops; i > 0; --i) {
        const db_op *o = &s->staged[i - 1];

        if (o->key == key) {
            if (o->op == 1) {
                *val = o->val;
                *len = o->len;
                return 1;
            }
            return -1;
        }
    }
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state s;
    db_op pending[DB_MAX_OPS];
    unsigned int npending = 0;
    uint32_t pending_tid = 0;
    int have_pending = 0;
    size_t off;
    size_t end_off;
    size_t i;
    int all_zero = 1;

    if (d == NULL)
        return -DB_EINVAL;
    memset(d->opaque, 0, DB_STATE_BYTES);
    if (image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    for (i = 0; i < DB_IMAGE_BYTES; ++i) {
        if (image[i] != 0) {
            all_zero = 0;
            break;
        }
    }

    memset(&s, 0, sizeof s);
    s.magic = DB_STATE_MAGIC;
    s.is_open = 1;
    s.image = image;
    s.image_len = image_len;
    s.log_end = DB_HEADER_BYTES;

    if (all_zero) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        image[4] = 1;
        image[5] = 0;
        for (i = 6; i < DB_HEADER_BYTES; ++i)
            image[i] = 0;
        state_save(d, &s);
        return 0;
    }

    if (image[0] != 'K' || image[1] != 'V' || image[2] != 'D' ||
        image[3] != 'B')
        return -DB_ECORRUPT;
    if (image[4] != 1 || image[5] != 0)
        return -DB_ECORRUPT;
    for (i = 6; i < DB_HEADER_BYTES; ++i)
        if (image[i] != 0)
            return -DB_ECORRUPT;

    end_off = DB_HEADER_BYTES;
    for (off = DB_HEADER_BYTES; off + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         off += DB_ENTRY_BYTES) {
        const unsigned char *e = image + off;
        uint32_t tid;
        unsigned int op;
        unsigned int len;

        if (entry_blank(e))
            break;
        if (!entry_valid(e))
            return -DB_ECORRUPT;

        tid = rd32(e);
        op = e[4];
        len = e[5];

        if (op == 3) {
            if (have_pending) {
                unsigned int k;

                if (tid != pending_tid)
                    return -DB_ECORRUPT;
                for (k = 0; k < npending; ++k) {
                    if (pending[k].op == 1) {
                        if (!table_put(s.table, &s.nrecords, pending[k].key,
                                       pending[k].val, pending[k].len))
                            return -DB_ECORRUPT;
                    } else {
                        table_del(s.table, &s.nrecords, pending[k].key);
                    }
                }
                have_pending = 0;
                npending = 0;
            }
            s.seq = tid;
            end_off = off + DB_ENTRY_BYTES;
        } else {
            if (have_pending) {
                if (tid != pending_tid)
                    return -DB_ECORRUPT;
            } else {
                have_pending = 1;
                pending_tid = tid;
                npending = 0;
            }
            if (npending >= DB_MAX_OPS)
                return -DB_ECORRUPT;
            pending[npending].key = rd32(e + 8);
            pending[npending].op = (unsigned char)op;
            pending[npending].len = (unsigned char)len;
            if (len != 0)
                memcpy(pending[npending].val, e + 12, len);
            npending += 1;
        }
    }

    /* Anything past the last commit is an uncommitted tail: drop it. */
    s.log_end = (uint32_t)end_off;
    if (end_off < DB_IMAGE_BYTES)
        memset(image + end_off, 0, DB_IMAGE_BYTES - end_off);
    state_save(d, &s);
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    memset(d->opaque, 0, DB_STATE_BYTES);
    return 0;
}

int db_begin(db *d)
{
    db_state s;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    if (s.active)
        return -DB_EINVAL;
    s.active = 1;
    s.nops = 0;
    state_save(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state s;
    db_op *o;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL)
        return -DB_EINVAL;
    if (len != 0 && val == NULL)
        return -DB_EINVAL;
    if (s.nops >= DB_MAX_OPS)
        return -DB_EFULL;

    o = &s.staged[s.nops];
    o->key = key;
    o->op = 1;
    o->len = (unsigned char)len;
    if (len != 0)
        memcpy(o->val, val, len);
    s.nops += 1;
    state_save(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state s;
    db_op *o;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    if (s.nops >= DB_MAX_OPS)
        return -DB_EFULL;

    o = &s.staged[s.nops];
    o->key = key;
    o->op = 2;
    o->len = 0;
    s.nops += 1;
    state_save(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state s;
    const unsigned char *vp = NULL;
    size_t vlen = 0;
    int found = 0;
    int rc;
    uint32_t i;

    if (out_len != NULL)
        *out_len = 0;
    if (out_len == NULL)
        return -DB_EINVAL;
    rc = state_load(d, &s);
    if (rc != 0)
        return rc;

    rc = staged_lookup(&s, key, &vp, &vlen);
    if (rc > 0) {
        found = 1;
    } else if (rc == 0) {
        for (i = 0; i < s.nrecords; ++i) {
            if (s.table[i].key == key) {
                found = 1;
                vp = s.table[i].val;
                vlen = s.table[i].len;
                break;
            }
        }
    }
    if (!found)
        return -DB_ENOENT;

    *out_len = vlen;
    if (out_cap < vlen)
        return -DB_EINVAL;
    if (vlen != 0) {
        if (out == NULL)
            return -DB_EINVAL;
        memcpy(out, vp, vlen);
    }
    return (long)vlen;
}

long db_count(db *d)
{
    db_state s;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    return (long)s.nrecords;
}

long db_seq(db *d)
{
    db_state s;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    return (long)s.seq;
}

long db_commit(db *d)
{
    db_state s;
    db_rec tab[DB_MAX_RECORDS];
    uint32_t ntab;
    uint32_t seq;
    uint32_t i;
    size_t need;
    size_t off;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;

    ntab = s.nrecords;
    if (ntab != 0)
        memcpy(tab, s.table, ntab * sizeof tab[0]);

    /* Apply to a scratch table first so a failure leaves everything intact. */
    for (i = 0; i < s.nops; ++i) {
        const db_op *o = &s.staged[i];

        if (o->op == 1) {
            if (!table_put(tab, &ntab, o->key, o->val, o->len))
                return -DB_EFULL;
        } else if (o->op == 2) {
            table_del(tab, &ntab, o->key);
        } else {
            return -DB_EINVAL;
        }
    }

    need = ((size_t)s.nops + 1) * DB_ENTRY_BYTES;
    if ((size_t)s.log_end + need > DB_IMAGE_BYTES)
        return -DB_ENOSPC;

    seq = s.seq + 1;
    off = s.log_end;
    for (i = 0; i < s.nops; ++i) {
        const db_op *o = &s.staged[i];

        entry_write(s.image + off, seq, o->op, o->len, o->key, o->val);
        off += DB_ENTRY_BYTES;
    }
    entry_write(s.image + off, seq, 3, 0, 0, NULL);
    off += DB_ENTRY_BYTES;

    if (ntab != 0)
        memcpy(s.table, tab, ntab * sizeof tab[0]);
    s.nrecords = ntab;
    s.seq = seq;
    s.log_end = (uint32_t)off;
    s.active = 0;
    s.nops = 0;
    state_save(d, &s);
    return (long)seq;
}

int db_rollback(db *d)
{
    db_state s;
    int rc;

    rc = state_load(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    s.active = 0;
    s.nops = 0;
    state_save(d, &s);
    return 0;
}
