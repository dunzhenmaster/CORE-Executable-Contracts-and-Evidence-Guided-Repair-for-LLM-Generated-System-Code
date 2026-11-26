/*
 * db.c - tiny single-image transactional key/value store.
 *
 * The caller-supplied db object holds a private copy of the store state; the
 * image holds a 16-byte header followed by fixed-size 48-byte log entries.
 * Commits append one entry per staged operation plus a terminating commit
 * entry; recovery replays whole committed transactions and drops an
 * uncommitted tail.
 */

#include "db.h"

#include <string.h>

#define DB_STATE_MAGIC 0x4B564442u /* private sanity marker */
#define DB_OP_PUT      1u
#define DB_OP_DEL      2u
#define DB_OP_COMMIT   3u

#define ENTRY_TXID 0
#define ENTRY_OP   4
#define ENTRY_LEN  5
#define ENTRY_KEY  8
#define ENTRY_VAL  12
#define ENTRY_SUM  36

typedef struct {
    uint32_t key;
    uint32_t len;
    unsigned char val[DB_MAX_VAL];
} db_rec;

typedef struct {
    uint32_t key;
    uint32_t len;
    uint32_t op;
    unsigned char val[DB_MAX_VAL];
} db_op;

typedef struct {
    uint32_t magic;
    uint32_t is_open;
    uint32_t log_end;    /* first byte after the last committed entry */
    uint32_t seq;        /* transaction id of the last commit */
    uint32_t count;      /* number of committed records */
    uint32_t tx_active;
    uint32_t nops;       /* staged operations in the active transaction */
    uint32_t spare;
    unsigned char *image;
    db_rec recs[DB_MAX_RECORDS];
    db_op ops[DB_MAX_OPS];
} db_state;

typedef char db_state_must_fit[(sizeof(db_state) <= DB_STATE_BYTES) ? 1 : -1];

static uint32_t rd_le32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void wr_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static int entry_is_zero(const unsigned char *e)
{
    size_t i;

    for (i = 0; i < (size_t)DB_ENTRY_BYTES; i++) {
        if (e[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static int entry_is_valid(const unsigned char *e)
{
    uint32_t sum = 0;
    uint32_t op;
    uint32_t len;
    size_t i;

    if (e[6] != 0u || e[7] != 0u) {
        return 0;
    }
    for (i = 40; i < (size_t)DB_ENTRY_BYTES; i++) {
        if (e[i] != 0u) {
            return 0;
        }
    }
    for (i = 0; i < (size_t)ENTRY_SUM; i++) {
        sum += (uint32_t)e[i];
    }
    if (sum != rd_le32(e + ENTRY_SUM)) {
        return 0;
    }
    if (rd_le32(e + ENTRY_TXID) == 0u) {
        return 0;
    }
    op = (uint32_t)e[ENTRY_OP];
    len = (uint32_t)e[ENTRY_LEN];
    if (op != DB_OP_PUT && op != DB_OP_DEL && op != DB_OP_COMMIT) {
        return 0;
    }
    if (len > (uint32_t)DB_MAX_VAL) {
        return 0;
    }
    if (op != DB_OP_PUT && len != 0u) {
        return 0;
    }
    return 1;
}

static void entry_build(unsigned char *e, uint32_t txid, uint32_t op,
                        uint32_t key, const unsigned char *val, uint32_t len)
{
    uint32_t sum = 0;
    size_t i;

    memset(e, 0, (size_t)DB_ENTRY_BYTES);
    wr_le32(e + ENTRY_TXID, txid);
    e[ENTRY_OP] = (unsigned char)op;
    e[ENTRY_LEN] = (unsigned char)len;
    wr_le32(e + ENTRY_KEY, key);
    if (len > 0u && val != NULL) {
        memcpy(e + ENTRY_VAL, val, (size_t)len);
    }
    for (i = 0; i < (size_t)ENTRY_SUM; i++) {
        sum += (uint32_t)e[i];
    }
    wr_le32(e + ENTRY_SUM, sum);
}

static int table_find(const db_rec *recs, uint32_t count, uint32_t key)
{
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (recs[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static int table_put(db_rec *recs, uint32_t *count, uint32_t key,
                     const unsigned char *val, uint32_t len)
{
    int idx = table_find(recs, *count, key);

    if (idx < 0) {
        if (*count >= (uint32_t)DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
        idx = (int)(*count);
        recs[idx].key = key;
        recs[idx].len = 0;
        memset(recs[idx].val, 0, sizeof recs[idx].val);
        (*count)++;
    }
    recs[idx].len = len;
    if (len > 0u) {
        memcpy(recs[idx].val, val, (size_t)len);
    }
    if (len < (uint32_t)DB_MAX_VAL) {
        memset(recs[idx].val + len, 0, (size_t)DB_MAX_VAL - (size_t)len);
    }
    return 0;
}

static void table_del(db_rec *recs, uint32_t *count, uint32_t key)
{
    int idx = table_find(recs, *count, key);
    uint32_t last;

    if (idx < 0) {
        return;
    }
    last = *count - 1u;
    if ((uint32_t)idx != last) {
        recs[idx] = recs[last];
    }
    (*count)--;
    memset(&recs[last], 0, sizeof recs[last]);
}

static void state_save(db *d, const db_state *s)
{
    memset(d->opaque, 0, sizeof d->opaque);
    memcpy(d->opaque, s, sizeof *s);
}

static int state_load_open(const db *d, db_state *s)
{
    if (d == NULL) {
        return 0;
    }
    memcpy(s, d->opaque, sizeof *s);
    return s->magic == DB_STATE_MAGIC && s->is_open == 1u;
}

/*
 * Rebuild the table from a validated-header image.  Entries are replayed in
 * transaction groups.  An incomplete trailing transaction is ignored; any
 * malformed entry or an out-of-order transaction grouping is corruption.
 */
static int scan_image(db_state *s)
{
    db_rec recs[DB_MAX_RECORDS];
    db_op pending[DB_MAX_OPS];
    uint32_t count = 0;
    uint32_t last_seq = 0;
    uint32_t cur_id = 0;
    uint32_t pend_n = 0;
    int pend_overflow = 0;
    size_t off = DB_HEADER_BYTES;
    size_t end = DB_HEADER_BYTES;

    while (off + (size_t)DB_ENTRY_BYTES <= (size_t)DB_IMAGE_BYTES) {
        const unsigned char *e = s->image + off;
        uint32_t id;
        uint32_t key;
        uint32_t len;
        uint32_t op;
        uint32_t i;

        if (entry_is_zero(e)) {
            break;
        }
        if (!entry_is_valid(e)) {
            return -DB_ECORRUPT;
        }

        id = rd_le32(e + ENTRY_TXID);
        op = (uint32_t)e[ENTRY_OP];
        len = (uint32_t)e[ENTRY_LEN];
        key = rd_le32(e + ENTRY_KEY);

        if (cur_id != 0u) {
            if (id != cur_id) {
                return -DB_ECORRUPT;
            }
        } else {
            if (id <= last_seq) {
                return -DB_ECORRUPT;
            }
        }

        if (op == DB_OP_COMMIT) {
            if (cur_id != 0u) {
                if (pend_overflow) {
                    return -DB_ECORRUPT;
                }
                for (i = 0; i < pend_n; i++) {
                    int rc;

                    if (pending[i].op == DB_OP_PUT) {
                        rc = table_put(recs, &count, pending[i].key,
                                       pending[i].val, pending[i].len);
                    } else {
                        table_del(recs, &count, pending[i].key);
                        rc = 0;
                    }
                    if (rc < 0) {
                        return -DB_ECORRUPT;
                    }
                }
                pend_n = 0;
                cur_id = 0;
            }
            last_seq = id;
            end = off + (size_t)DB_ENTRY_BYTES;
        } else {
            if (cur_id == 0u) {
                cur_id = id;
                pend_n = 0;
                pend_overflow = 0;
            }
            if (!pend_overflow) {
                if (pend_n < (uint32_t)DB_MAX_OPS) {
                    pending[pend_n].key = key;
                    pending[pend_n].len = len;
                    pending[pend_n].op = op;
                    if (len > 0u) {
                        memcpy(pending[pend_n].val, e + ENTRY_VAL, (size_t)len);
                    }
                    pend_n++;
                } else {
                    pend_overflow = 1;
                }
            }
        }

        off += (size_t)DB_ENTRY_BYTES;
    }

    for (cur_id = 0; cur_id < count; cur_id++) {
        s->recs[cur_id] = recs[cur_id];
    }
    for (; cur_id < (uint32_t)DB_MAX_RECORDS; cur_id++) {
        memset(&s->recs[cur_id], 0, sizeof s->recs[cur_id]);
    }
    s->count = count;
    s->seq = last_seq;
    s->log_end = (uint32_t)end;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state s;
    size_t i;
    int empty = 1;
    int rc;

    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, sizeof d->opaque);
    if (image == NULL || image_len < (size_t)DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    memset(&s, 0, sizeof s);
    s.image = image;

    for (i = 0; i < (size_t)DB_IMAGE_BYTES; i++) {
        if (image[i] != 0u) {
            empty = 0;
            break;
        }
    }

    if (empty) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        image[4] = 1u;
        image[5] = 0u;
        memset(image + 6, 0, (size_t)DB_IMAGE_BYTES - 6u);
        s.magic = DB_STATE_MAGIC;
        s.is_open = 1u;
        s.log_end = (uint32_t)DB_HEADER_BYTES;
        s.seq = 0u;
        s.count = 0u;
        s.tx_active = 0u;
        s.nops = 0u;
        state_save(d, &s);
        return 0;
    }

    if (image[0] != 'K' || image[1] != 'V' ||
        image[2] != 'D' || image[3] != 'B') {
        return -DB_ECORRUPT;
    }
    if (image[4] != 1u || image[5] != 0u) {
        return -DB_ECORRUPT;
    }
    for (i = 6; i < (size_t)DB_HEADER_BYTES; i++) {
        if (image[i] != 0u) {
            return -DB_ECORRUPT;
        }
    }

    rc = scan_image(&s);
    if (rc < 0) {
        return rc;
    }

    /* Discard any bytes that were not part of a committed transaction. */
    if (s.log_end < (uint32_t)DB_IMAGE_BYTES) {
        memset(image + s.log_end, 0,
               (size_t)DB_IMAGE_BYTES - (size_t)s.log_end);
    }

    s.magic = DB_STATE_MAGIC;
    s.is_open = 1u;
    s.tx_active = 0u;
    s.nops = 0u;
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
    db_state s;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    if (s.tx_active) {
        return -DB_EINVAL;
    }
    s.tx_active = 1u;
    s.nops = 0u;
    state_save(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state s;
    db_op *op;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.tx_active) {
        return -DB_EINVAL;
    }
    if (len > (size_t)DB_MAX_VAL) {
        return -DB_EINVAL;
    }
    if (val == NULL && len != 0u) {
        return -DB_EINVAL;
    }
    if (s.nops >= (uint32_t)DB_MAX_OPS) {
        return -DB_EFULL;
    }

    op = &s.ops[s.nops];
    op->key = key;
    op->len = (uint32_t)len;
    op->op = DB_OP_PUT;
    if (len > 0u) {
        memcpy(op->val, val, len);
    }
    if (len < (size_t)DB_MAX_VAL) {
        memset(op->val + len, 0, (size_t)DB_MAX_VAL - len);
    }
    s.nops++;
    state_save(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state s;
    db_op *op;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.tx_active) {
        return -DB_EINVAL;
    }
    if (s.nops >= (uint32_t)DB_MAX_OPS) {
        return -DB_EFULL;
    }

    op = &s.ops[s.nops];
    op->key = key;
    op->len = 0u;
    op->op = DB_OP_DEL;
    memset(op->val, 0, sizeof op->val);
    s.nops++;
    state_save(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state s;
    const unsigned char *src = NULL;
    size_t len = 0;
    int idx;

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (out_len == NULL || !state_load_open(d, &s)) {
        return -DB_EINVAL;
    }

    if (s.tx_active) {
        uint32_t i = s.nops;

        while (i > 0u) {
            i--;
            if (s.ops[i].key == key) {
                if (s.ops[i].op == DB_OP_DEL) {
                    return -DB_ENOENT;
                }
                src = s.ops[i].val;
                len = (size_t)s.ops[i].len;
                break;
            }
        }
    }
    if (src == NULL) {
        idx = table_find(s.recs, s.count, key);
        if (idx < 0) {
            return -DB_ENOENT;
        }
        src = s.recs[idx].val;
        len = (size_t)s.recs[idx].len;
    }

    if (len > out_cap) {
        return -DB_EINVAL;
    }
    if (len > 0u) {
        if (out == NULL) {
            return -DB_EINVAL;
        }
        memmove(out, src, len);
    }
    *out_len = len;
    return (long)len;
}

long db_count(db *d)
{
    db_state s;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    return (long)s.count;
}

long db_seq(db *d)
{
    db_state s;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    return (long)s.seq;
}

long db_commit(db *d)
{
    db_state s;
    db_rec tmp[DB_MAX_RECORDS];
    unsigned char entry[DB_ENTRY_BYTES];
    uint32_t tcount;
    uint32_t txid;
    uint32_t off;
    uint32_t i;
    size_t avail;
    int rc;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.tx_active) {
        return -DB_EINVAL;
    }

    /* Determine the resulting table without touching the live state. */
    tcount = s.count;
    if (tcount > (uint32_t)DB_MAX_RECORDS ||
        s.log_end > (uint32_t)DB_IMAGE_BYTES ||
        s.nops > (uint32_t)DB_MAX_OPS) {
        return -DB_ECORRUPT;
    }
    memcpy(tmp, s.recs, (size_t)tcount * sizeof tmp[0]);
    for (i = 0; i < s.nops; i++) {
        if (s.ops[i].op == DB_OP_PUT) {
            rc = table_put(tmp, &tcount, s.ops[i].key, s.ops[i].val,
                           s.ops[i].len);
            if (rc < 0) {
                return rc;
            }
        } else {
            table_del(tmp, &tcount, s.ops[i].key);
        }
    }

    avail = ((size_t)DB_IMAGE_BYTES - (size_t)s.log_end) /
            (size_t)DB_ENTRY_BYTES;
    if ((size_t)s.nops + 1u > avail) {
        return -DB_ENOSPC;
    }

    txid = s.seq + 1u;
    off = s.log_end;
    for (i = 0; i < s.nops; i++) {
        entry_build(entry, txid, s.ops[i].op, s.ops[i].key, s.ops[i].val,
                    s.ops[i].len);
        memcpy(s.image + off, entry, (size_t)DB_ENTRY_BYTES);
        off += (uint32_t)DB_ENTRY_BYTES;
    }
    entry_build(entry, txid, DB_OP_COMMIT, 0u, NULL, 0u);
    memcpy(s.image + off, entry, (size_t)DB_ENTRY_BYTES);
    off += (uint32_t)DB_ENTRY_BYTES;

    s.log_end = off;
    s.seq = txid;
    s.count = tcount;
    for (i = 0; i < tcount; i++) {
        s.recs[i] = tmp[i];
    }
    for (; i < (uint32_t)DB_MAX_RECORDS; i++) {
        memset(&s.recs[i], 0, sizeof s.recs[i]);
    }
    s.tx_active = 0u;
    s.nops = 0u;
    state_save(d, &s);
    return (long)txid;
}

int db_rollback(db *d)
{
    db_state s;

    if (!state_load_open(d, &s)) {
        return -DB_EINVAL;
    }
    if (!s.tx_active) {
        return -DB_EINVAL;
    }
    s.tx_active = 0u;
    s.nops = 0u;
    state_save(d, &s);
    return 0;
}
