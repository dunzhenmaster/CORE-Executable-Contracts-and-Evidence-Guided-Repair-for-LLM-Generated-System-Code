#include "db.h"

#include <string.h>

/*
 * Implementation of the tiny transactional key/value store declared in db.h.
 * All runtime state lives inside the caller-provided db.opaque blob; the image
 * is the only durable state and is rebuilt by replaying its log on db_open().
 */

struct db_record {
    uint32_t key;
    unsigned int used;
    size_t len;
    unsigned char val[DB_MAX_VAL];
};

struct db_op {
    unsigned char op;            /* 1 = put, 2 = delete */
    uint32_t key;
    size_t len;
    unsigned char val[DB_MAX_VAL];
};

struct db_state {
    unsigned char *image;
    size_t image_len;
    int open;
    int active;                  /* a transaction is in progress */
    uint32_t seq;                /* last committed transaction id */
    size_t log_off;              /* image offset of the next log entry */
    size_t nops;                 /* staged op count */
    size_t count;                /* committed record count */
    struct db_record table[DB_MAX_RECORDS];
    struct db_op staged[DB_MAX_OPS];
};

_Static_assert(sizeof(struct db_state) <= DB_STATE_BYTES,
               "db_state does not fit in db.opaque");

static struct db_state *S(db *d)
{
    return (struct db_state *)(void *)d->opaque;
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int table_find(const struct db_record *t, uint32_t key)
{
    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (t[i].used && t[i].key == key)
            return (int)i;
    }
    return -1;
}

/* Apply one put/delete to a table image. Returns 0 or -DB_EFULL. */
static int table_apply(struct db_record *t, size_t *count,
                       unsigned char op, uint32_t key,
                       const unsigned char *val, size_t len)
{
    int slot = table_find(t, key);

    if (op == 2) {               /* delete */
        if (slot >= 0) {
            t[slot].used = 0;
            (*count)--;
        }
        return 0;
    }

    if (slot >= 0) {
        t[slot].len = len;
        if (len)
            memcpy(t[slot].val, val, len);
        return 0;
    }

    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (!t[i].used) {
            t[i].used = 1;
            t[i].key = key;
            t[i].len = len;
            if (len)
                memcpy(t[i].val, val, len);
            (*count)++;
            return 0;
        }
    }
    return -DB_EFULL;
}

/* Serialise one log entry (little endian, checksum included). */
static void build_entry(unsigned char e[DB_ENTRY_BYTES], uint32_t txid,
                        unsigned char op, uint32_t key,
                        const unsigned char *val, size_t len)
{
    memset(e, 0, DB_ENTRY_BYTES);
    put32(e, txid);
    e[4] = op;
    e[5] = (unsigned char)len;
    put32(e + 8, key);
    if (op == 1 && len)
        memcpy(e + 12, val, len);

    uint32_t sum = 0;
    for (int i = 0; i < 36; i++)
        sum += e[i];
    put32(e + 36, sum);
}

/* Validate the fixed fields and checksum of one committed entry. */
static int validate_entry(const unsigned char *e,
                          unsigned char *op, size_t *len)
{
    if (e[6] != 0 || e[7] != 0)
        return -DB_ECORRUPT;
    for (int i = 40; i < DB_ENTRY_BYTES; i++) {
        if (e[i] != 0)
            return -DB_ECORRUPT;
    }

    uint32_t sum = 0;
    for (int i = 0; i < 36; i++)
        sum += e[i];
    if (sum != get32(e + 36))
        return -DB_ECORRUPT;

    *op = e[4];
    *len = e[5];
    if (*op == 1) {
        if (*len > DB_MAX_VAL)
            return -DB_ECORRUPT;
    } else if (*op == 2 || *op == 3) {
        if (*len != 0)
            return -DB_ECORRUPT;
    } else {
        return -DB_ECORRUPT;
    }
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    struct db_state *s = S(d);
    memset(s, 0, sizeof *s);
    s->image = image;
    s->image_len = image_len;
    s->log_off = DB_HEADER_BYTES;

    static const unsigned char magic[4] = { 'K', 'V', 'D', 'B' };
    int header_zero = 1;
    for (int i = 0; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0) {
            header_zero = 0;
            break;
        }
    }

    if (header_zero) {
        /* A zero header is only valid on a fully zero image. */
        for (size_t i = DB_HEADER_BYTES; i < DB_IMAGE_BYTES; i++) {
            if (image[i] != 0)
                return -DB_ECORRUPT;
        }
        memcpy(image, magic, 4);
        put32(image + 4, 1u);    /* version 1 occupies bytes 4..5 */
        /* bytes 6..15 stay zero */
    } else {
        if (memcmp(image, magic, 4) != 0)
            return -DB_ECORRUPT;
        if (get32(image + 4) != 1u)
            return -DB_ECORRUPT;
        for (int i = 6; i < DB_HEADER_BYTES; i++) {
            if (image[i] != 0)
                return -DB_ECORRUPT;
        }
    }

    /* Replay the log, rebuilding the committed table. */
    uint32_t expect_id = 1;      /* next transaction id we expect */
    uint32_t cur_id = 0;         /* id of the open transaction, 0 if between */
    size_t ops_in = 0;
    size_t off = DB_HEADER_BYTES;

    while (off + DB_ENTRY_BYTES <= DB_IMAGE_BYTES) {
        unsigned char *e = image + off;

        int empty = 1;
        for (int i = 0; i < DB_ENTRY_BYTES; i++) {
            if (e[i] != 0) {
                empty = 0;
                break;
            }
        }
        if (empty) {
            /* Entries are append-only: everything past the first empty
             * slot must also be zero. */
            for (size_t j = off; j < DB_IMAGE_BYTES; j++) {
                if (image[j] != 0)
                    return -DB_ECORRUPT;
            }
            break;
        }

        uint32_t txid = get32(e);
        if (txid == 0)
            return -DB_ECORRUPT;

        unsigned char op;
        size_t len;
        int rc = validate_entry(e, &op, &len);
        if (rc < 0)
            return rc;

        if (cur_id == 0) {
            if (txid != expect_id)
                return -DB_ECORRUPT;
            if (op == 3) {
                /* Commit of an empty transaction. */
                expect_id++;
                off += DB_ENTRY_BYTES;
                continue;
            }
            cur_id = txid;
            ops_in = 0;
        } else if (txid != cur_id) {
            return -DB_ECORRUPT;
        }

        if (op == 3) {
            cur_id = 0;
            expect_id++;
        } else {
            ops_in++;
            if (ops_in > DB_MAX_OPS)
                return -DB_ECORRUPT;
            rc = table_apply(s->table, &s->count, op, get32(e + 8),
                             e + 12, len);
            if (rc < 0)
                return -DB_ECORRUPT;
        }
        off += DB_ENTRY_BYTES;
    }

    if (cur_id != 0)             /* transaction without a commit entry */
        return -DB_ECORRUPT;

    s->seq = expect_id - 1;
    s->log_off = off;
    s->open = 1;
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return 0;
    struct db_state *s = S(d);
    s->open = 0;
    s->active = 0;
    s->nops = 0;
    return 0;
}

int db_begin(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    if (s->active)
        return -DB_EINVAL;
    s->active = 1;
    s->nops = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL || (len > 0 && val == NULL))
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct db_op *o = &s->staged[s->nops++];
    o->op = 1;
    o->key = key;
    o->len = len;
    if (len)
        memcpy(o->val, val, len);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct db_op *o = &s->staged[s->nops++];
    o->op = 2;
    o->key = key;
    o->len = 0;
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open || out == NULL || out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;

    /* Staged writes take precedence; the latest staged op on this key wins. */
    if (s->active) {
        for (long i = (long)s->nops - 1; i >= 0; i--) {
            const struct db_op *o = &s->staged[i];
            if (o->key != key)
                continue;
            if (o->op == 2)
                return -DB_ENOENT;
            *out_len = o->len;
            size_t n = o->len < out_cap ? o->len : out_cap;
            if (n)
                memcpy(out, o->val, n);
            return (long)o->len;
        }
    }

    int slot = table_find(s->table, key);
    if (slot < 0)
        return -DB_ENOENT;

    const struct db_record *r = &s->table[slot];
    *out_len = r->len;
    size_t n = r->len < out_cap ? r->len : out_cap;
    if (n)
        memcpy(out, r->val, n);
    return (long)r->len;
}

long db_count(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->count;
}

long db_seq(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->seq;
}

long db_commit(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;

    /* Simulate against a copy of the table to enforce the record cap. */
    struct db_record sim[DB_MAX_RECORDS];
    size_t sim_count = s->count;
    memcpy(sim, s->table, sizeof sim);
    for (size_t i = 0; i < s->nops; i++) {
        const struct db_op *o = &s->staged[i];
        int rc = table_apply(sim, &sim_count, o->op, o->key, o->val, o->len);
        if (rc < 0)
            return rc;          /* -DB_EFULL */
    }

    /* Every staged op plus one commit entry must fit in the image. */
    size_t need = (s->nops + 1) * DB_ENTRY_BYTES;
    if (s->log_off + need > DB_IMAGE_BYTES)
        return -DB_ENOSPC;

    uint32_t txid = s->seq + 1;
    size_t off = s->log_off;
    for (size_t i = 0; i < s->nops; i++) {
        const struct db_op *o = &s->staged[i];
        build_entry(s->image + off, txid, o->op, o->key, o->val, o->len);
        off += DB_ENTRY_BYTES;
    }
    build_entry(s->image + off, txid, 3, 0, NULL, 0);
    off += DB_ENTRY_BYTES;

    /* Durable log written: now update the in-memory table. */
    for (size_t i = 0; i < s->nops; i++) {
        const struct db_op *o = &s->staged[i];
        (void)table_apply(s->table, &s->count, o->op, o->key,
                          o->val, o->len);
    }
    s->seq = txid;
    s->log_off = off;
    s->nops = 0;
    s->active = 0;
    return (long)txid;
}

int db_rollback(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = S(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    s->active = 0;
    s->nops = 0;
    return 0;
}
