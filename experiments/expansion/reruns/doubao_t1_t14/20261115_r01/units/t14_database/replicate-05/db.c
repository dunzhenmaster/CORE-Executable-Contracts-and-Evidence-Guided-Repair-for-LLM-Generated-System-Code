#include "db.h"

#include <string.h>

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

struct rec {
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
    uint8_t vlen;
    uint8_t used;
};

struct staged {
    uint8_t op;
    uint32_t key;
    uint8_t vlen;
    unsigned char val[DB_MAX_VAL];
};

struct db_state {
    unsigned char *image;
    size_t image_len;
    int open;
    int active;
    uint32_t seq;
    size_t nrec;
    size_t nops;
    size_t log_entries;
    struct rec tab[DB_MAX_RECORDS];
    struct staged stage[DB_MAX_OPS];
};

_Static_assert(sizeof(struct db_state) <= DB_STATE_BYTES, "db_state exceeds DB_STATE_BYTES");

static struct db_state *STATE(db *d)
{
    return (struct db_state *)d->opaque;
}

static void put16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xff);
    p[1] = (unsigned char)((v >> 8) & 0xff);
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xff);
    p[1] = (unsigned char)((v >> 8) & 0xff);
    p[2] = (unsigned char)((v >> 16) & 0xff);
    p[3] = (unsigned char)((v >> 24) & 0xff);
}

static uint16_t get16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* checksum = sum of bytes 0..35, modulo 2^32 */
static uint32_t entry_checksum(const unsigned char *e)
{
    uint32_t sum = 0;
    for (int i = 0; i < 36; i++)
        sum += e[i];
    return sum;
}

static void write_entry(unsigned char *e, uint32_t txid, uint8_t op,
                        uint32_t key, const unsigned char *val, uint8_t vlen)
{
    memset(e, 0, DB_ENTRY_BYTES);
    put32(e + 0, txid);
    e[4] = op;
    e[5] = vlen;
    put32(e + 8, key);
    if (op == OP_PUT && vlen > 0)
        memcpy(e + 12, val, vlen);
    put32(e + 36, entry_checksum(e));
}

static int rec_find(const struct db_state *s, uint32_t key)
{
    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (s->tab[i].used && s->tab[i].key == key)
            return (int)i;
    }
    return -1;
}

static int rec_free_slot(const struct db_state *s)
{
    for (size_t i = 0; i < DB_MAX_RECORDS; i++) {
        if (!s->tab[i].used)
            return (int)i;
    }
    return -1;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    struct db_state *s = STATE(d);
    memset(s, 0, sizeof *s);
    s->image = image;
    s->image_len = image_len;

    int header_zero = 1;
    for (int i = 0; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0) {
            header_zero = 0;
            break;
        }
    }

    if (header_zero) {
        /* All-zero image: create a fresh database. */
        memset(image, 0, DB_IMAGE_BYTES);
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        put16(image + 4, 1);
        s->open = 1;
        return 0;
    }

    /* Validate header. */
    if (image[0] != 'K' || image[1] != 'V' ||
        image[2] != 'D' || image[3] != 'B')
        return -DB_ECORRUPT;
    if (get16(image + 4) != 1)
        return -DB_ECORRUPT;
    for (int i = 6; i < DB_HEADER_BYTES; i++) {
        if (image[i] != 0)
            return -DB_ECORRUPT;
    }

    size_t cap = (DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    uint32_t expect_tx = 1;
    int in_tx = 0;
    int ended = 0;
    size_t used_entries = 0;

    for (size_t i = 0; i < cap; i++) {
        unsigned char *e = image + DB_HEADER_BYTES + i * DB_ENTRY_BYTES;

        int zero = 1;
        for (int k = 0; k < DB_ENTRY_BYTES; k++) {
            if (e[k] != 0) {
                zero = 0;
                break;
            }
        }

        if (zero) {
            ended = 1;
            continue;
        }
        if (ended)
            return -DB_ECORRUPT; /* data after an empty slot */

        if (e[6] != 0 || e[7] != 0)
            return -DB_ECORRUPT;
        for (int k = 40; k < DB_ENTRY_BYTES; k++) {
            if (e[k] != 0)
                return -DB_ECORRUPT;
        }
        if (get32(e + 36) != entry_checksum(e))
            return -DB_ECORRUPT;

        uint32_t txid = get32(e + 0);
        uint8_t op = e[4];
        uint8_t vlen = e[5];
        uint32_t key = get32(e + 8);

        if (txid != expect_tx)
            return -DB_ECORRUPT;

        if (op == OP_PUT) {
            if (vlen > DB_MAX_VAL)
                return -DB_ECORRUPT;
            int j = rec_find(s, key);
            if (j < 0) {
                if (s->nrec >= DB_MAX_RECORDS)
                    return -DB_ECORRUPT;
                j = rec_free_slot(s);
                s->tab[j].used = 1;
                s->tab[j].key = key;
                s->nrec++;
            }
            s->tab[j].vlen = vlen;
            memcpy(s->tab[j].val, e + 12, vlen);
            in_tx = 1;
        } else if (op == OP_DEL) {
            if (vlen != 0)
                return -DB_ECORRUPT;
            int j = rec_find(s, key);
            if (j >= 0) {
                s->tab[j].used = 0;
                s->nrec--;
            }
            in_tx = 1;
        } else if (op == OP_COMMIT) {
            if (vlen != 0)
                return -DB_ECORRUPT;
            expect_tx++;
            in_tx = 0;
        } else {
            return -DB_ECORRUPT;
        }

        used_entries = i + 1;
    }

    if (in_tx)
        return -DB_ECORRUPT; /* log ends inside an uncommitted transaction */

    s->seq = expect_tx - 1;
    s->log_entries = used_entries;
    s->open = 1;
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    s->open = 0;
    s->active = 0;
    s->nops = 0;
    return 0;
}

int db_begin(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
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
    struct db_state *s = STATE(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    if (len > DB_MAX_VAL)
        return -DB_EINVAL;
    if (len > 0 && val == NULL)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct staged *o = &s->stage[s->nops++];
    o->op = OP_PUT;
    o->key = key;
    o->vlen = (uint8_t)len;
    if (len > 0)
        memcpy(o->val, val, len);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    if (s->nops >= DB_MAX_OPS)
        return -DB_EFULL;

    struct staged *o = &s->stage[s->nops++];
    o->op = OP_DEL;
    o->key = key;
    o->vlen = 0;
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    if (d == NULL || out_len == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open)
        return -DB_EINVAL;

    *out_len = 0;

    const unsigned char *src = NULL;
    size_t vlen = 0;

    if (s->active) {
        /* Staged writes take precedence; newest staged op wins. */
        for (long i = (long)s->nops - 1; i >= 0; i--) {
            if (s->stage[i].key == key) {
                if (s->stage[i].op == OP_DEL)
                    return -DB_ENOENT;
                src = s->stage[i].val;
                vlen = s->stage[i].vlen;
                goto found;
            }
        }
    }

    {
        int j = rec_find(s, key);
        if (j < 0)
            return -DB_ENOENT;
        src = s->tab[j].val;
        vlen = s->tab[j].vlen;
    }

found:
    *out_len = vlen;
    if (out == NULL || out_cap < vlen)
        return -DB_EINVAL;
    if (vlen > 0)
        memcpy(out, src, vlen);
    return (long)vlen;
}

long db_count(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->nrec;
}

long db_seq(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open)
        return -DB_EINVAL;
    return (long)s->seq;
}

long db_commit(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open)
        return -DB_EINVAL;
    if (!s->active)
        return -DB_EINVAL;

    size_t cap = (DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    size_t need = s->nops + 1; /* ops plus one commit entry */
    if (s->log_entries + need > cap)
        return -DB_ENOSPC;

    /* Dry-run the staged ops against a shadow table to detect EFULL
     * before touching either the image or the live table. */
    struct rec tmp[DB_MAX_RECORDS];
    memcpy(tmp, s->tab, sizeof tmp);
    size_t tn = s->nrec;

    for (size_t i = 0; i < s->nops; i++) {
        const struct staged *o = &s->stage[i];
        int j = -1;
        for (size_t k = 0; k < DB_MAX_RECORDS; k++) {
            if (tmp[k].used && tmp[k].key == o->key) {
                j = (int)k;
                break;
            }
        }
        if (o->op == OP_PUT) {
            if (j < 0) {
                if (tn >= DB_MAX_RECORDS)
                    return -DB_EFULL;
                for (size_t k = 0; k < DB_MAX_RECORDS; k++) {
                    if (!tmp[k].used) {
                        j = (int)k;
                        break;
                    }
                }
                tmp[j].used = 1;
                tmp[j].key = o->key;
                tn++;
            }
            tmp[j].vlen = o->vlen;
            memcpy(tmp[j].val, o->val, o->vlen);
        } else { /* OP_DEL */
            if (j >= 0) {
                tmp[j].used = 0;
                tn--;
            }
        }
    }

    /* Append the transaction's entries and its commit marker. */
    uint32_t txid = s->seq + 1;
    size_t pos = s->log_entries;

    for (size_t i = 0; i < s->nops; i++) {
        const struct staged *o = &s->stage[i];
        unsigned char *e = s->image + DB_HEADER_BYTES +
                           pos * DB_ENTRY_BYTES;
        write_entry(e, txid, o->op, o->key, o->val, o->vlen);
        pos++;
    }
    write_entry(s->image + DB_HEADER_BYTES + pos * DB_ENTRY_BYTES,
                txid, OP_COMMIT, 0, NULL, 0);
    pos++;

    /* Durable write succeeded: publish to the live table. */
    memcpy(s->tab, tmp, sizeof tmp);
    s->nrec = tn;
    s->log_entries = pos;
    s->seq = txid;
    s->active = 0;
    s->nops = 0;
    return (long)txid;
}

int db_rollback(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    struct db_state *s = STATE(d);
    if (!s->open || !s->active)
        return -DB_EINVAL;
    s->active = 0;
    s->nops = 0;
    return 0;
}
