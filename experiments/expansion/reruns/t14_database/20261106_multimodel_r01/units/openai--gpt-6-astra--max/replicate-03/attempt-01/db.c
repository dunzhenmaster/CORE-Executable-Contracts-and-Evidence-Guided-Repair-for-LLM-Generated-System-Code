#include "db.h"

#include <limits.h>
#include <string.h>

/* opaque has byte alignment: never cast it to a structure pointer. */
typedef struct {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} Record;

typedef struct {
    uint32_t key;
    unsigned char op;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} Operation;

typedef struct {
    uint32_t cookie;
    uint32_t cookie_check;
    unsigned char *image;
    size_t end;
    uint32_t seq;
    unsigned count;
    unsigned nops;
    unsigned active;
    Record records[DB_MAX_RECORDS];
    Operation ops[DB_MAX_OPS];
} State;

#define STATE_COOKIE UINT32_C(0x4b564431)
#define OP_PUT 1u
#define OP_DELETE 2u
#define OP_COMMIT 3u

_Static_assert(sizeof(State) <= DB_STATE_BYTES, "database state is too large");

static const unsigned char image_header[DB_HEADER_BYTES] = {
    'K', 'V', 'D', 'B', 1, 0
};

static int zero_bytes(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (p[i] != 0)
            return 0;
    return 1;
}

static uint32_t read_u32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_u32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t checksum(const unsigned char *p)
{
    uint32_t sum = 0;
    unsigned i;
    for (i = 0; i < 36; ++i)
        sum += p[i];
    return sum;
}

static int load_state(const db *d, State *s)
{
    if (d == NULL)
        return 0;
    memcpy(s, d->opaque, sizeof(*s));
    if (s->cookie != STATE_COOKIE || s->cookie_check != ~STATE_COOKIE)
        return 0;
    if (s->count > DB_MAX_RECORDS || s->nops > DB_MAX_OPS || s->active > 1)
        return 0;
    if (!s->active && s->nops != 0)
        return 0;
    if (s->end < DB_HEADER_BYTES || s->end > DB_IMAGE_BYTES ||
        (s->end - DB_HEADER_BYTES) % DB_ENTRY_BYTES != 0)
        return 0;
    if ((uintmax_t)s->seq > (uintmax_t)LONG_MAX || s->image == NULL)
        return 0;
    return 1;
}

static void save_state(db *d, const State *s)
{
    memcpy(d->opaque, s, sizeof(*s));
}

static int find_record(const Record *records, unsigned count, uint32_t key)
{
    unsigned i;
    for (i = 0; i < count; ++i)
        if (records[i].key == key)
            return (int)i;
    return -1;
}

static int is_last_operation(const Operation *ops, unsigned nops, unsigned i)
{
    unsigned j;
    for (j = i + 1; j < nops; ++j)
        if (ops[j].key == ops[i].key)
            return 0;
    return 1;
}

/* Work only on a private table. Capacity is checked on the final mapping,
 * so an atomic replacement need not delete before staging its new key. */
static int apply_operations(Record *records, unsigned *count,
                            const Operation *ops, unsigned nops)
{
    unsigned i;
    int at;
    for (i = 0; i < nops; ++i) {
        if (ops[i].op != OP_DELETE || !is_last_operation(ops, nops, i))
            continue;
        at = find_record(records, *count, ops[i].key);
        if (at >= 0) {
            --*count;
            if ((unsigned)at != *count)
                records[at] = records[*count];
            memset(&records[*count], 0, sizeof(records[*count]));
        }
    }
    for (i = 0; i < nops; ++i) {
        if (ops[i].op != OP_PUT || !is_last_operation(ops, nops, i))
            continue;
        at = find_record(records, *count, ops[i].key);
        if (at < 0) {
            if (*count == DB_MAX_RECORDS)
                return -DB_EFULL;
            at = (int)(*count);
            ++*count;
        }
        memset(&records[at], 0, sizeof(records[at]));
        records[at].key = ops[i].key;
        records[at].len = ops[i].len;
        if (ops[i].len != 0)
            memcpy(records[at].value, ops[i].value, ops[i].len);
    }
    return 0;
}

static int valid_entry(const unsigned char *entry)
{
    unsigned op = entry[4];
    unsigned len = entry[5];
    if (read_u32(entry) == 0)
        return 0;
    if (op != OP_PUT && op != OP_DELETE && op != OP_COMMIT)
        return 0;
    if (len > DB_MAX_VAL || (op != OP_PUT && len != 0))
        return 0;
    if (entry[6] != 0 || entry[7] != 0 ||
        !zero_bytes(entry + 12 + len, DB_MAX_VAL - len) ||
        !zero_bytes(entry + 40, 8))
        return 0;
    return checksum(entry) == read_u32(entry + 36);
}

static void encode_entry(unsigned char *entry, uint32_t seq, unsigned op,
                         uint32_t key, const unsigned char *value, unsigned len)
{
    memset(entry, 0, DB_ENTRY_BYTES);
    write_u32(entry, seq);
    entry[4] = (unsigned char)op;
    entry[5] = (unsigned char)len;
    write_u32(entry + 8, key);
    if (len != 0)
        memcpy(entry + 12, value, len);
    write_u32(entry + 36, checksum(entry));
}

static int overlapping(const void *a, size_t na, const void *b, size_t nb)
{
    uintptr_t x = (uintptr_t)a;
    uintptr_t y = (uintptr_t)b;
    return x <= y ? y - x < na : x - y < nb;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    State s;
    Operation pending[DB_MAX_OPS];
    unsigned n = 0;
    uint32_t txid = 0;
    int started = 0, bad = 0, gap = 0;
    size_t pos;

    if (d == NULL)
        return -DB_EINVAL;
    if (image == NULL || image_len < DB_IMAGE_BYTES) {
        memset(d->opaque, 0, sizeof(d->opaque));
        return -DB_EINVAL;
    }
    if (overlapping(d, sizeof(*d), image, DB_IMAGE_BYTES))
        return -DB_EINVAL;
    memset(d->opaque, 0, sizeof(d->opaque));
    memset(&s, 0, sizeof(s));
    memset(pending, 0, sizeof(pending));
    s.cookie = STATE_COOKIE;
    s.cookie_check = ~STATE_COOKIE;
    s.image = image;
    s.end = DB_HEADER_BYTES;

    if (zero_bytes(image, DB_IMAGE_BYTES)) {
        memcpy(image, image_header, sizeof(image_header));
        save_state(d, &s);
        return 0;
    }
    if (memcmp(image, image_header, sizeof(image_header)) != 0)
        return -DB_ECORRUPT;

    /* A malformed operation matters only if a later commit seals it.
     * Keep scanning after holes too, so a damaged committed prefix cannot
     * masquerade as an ordinary end-of-log. An uncommitted suffix is ignored. */
    for (pos = DB_HEADER_BYTES; pos + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         pos += DB_ENTRY_BYTES) {
        const unsigned char *entry = image + pos;
        uint32_t id;
        unsigned op;
        int valid;
        if (zero_bytes(entry, DB_ENTRY_BYTES)) {
            gap = 1;
            continue;
        }
        id = read_u32(entry);
        op = entry[4];
        valid = valid_entry(entry);
        if (gap || !valid || id <= s.seq ||
            (uintmax_t)id > (uintmax_t)LONG_MAX)
            bad = 1;
        if (!started) {
            txid = id;
            started = 1;
        } else if (txid != id) {
            bad = 1;
        }
        if (op == OP_COMMIT) {
            if (bad || n > DB_MAX_OPS)
                return -DB_ECORRUPT;
            if (apply_operations(s.records, &s.count, pending, n) != 0)
                return -DB_ECORRUPT;
            s.seq = id;
            s.end = pos + DB_ENTRY_BYTES;
            n = 0;
            txid = 0;
            started = 0;
            bad = 0;
        } else {
            if (n >= DB_MAX_OPS || (op != OP_PUT && op != OP_DELETE)) {
                bad = 1;
            } else if (valid) {
                memset(&pending[n], 0, sizeof(pending[n]));
                pending[n].key = read_u32(entry + 8);
                pending[n].op = (unsigned char)op;
                pending[n].len = entry[5];
                if (entry[5] != 0)
                    memcpy(pending[n].value, entry + 12, entry[5]);
            }
            ++n;
        }
    }
    save_state(d, &s);
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    memset(d->opaque, 0, sizeof(d->opaque));
    return 0;
}

int db_begin(db *d)
{
    State s;
    if (!load_state(d, &s) || s.active)
        return -DB_EINVAL;
    s.active = 1;
    s.nops = 0;
    memset(s.ops, 0, sizeof(s.ops));
    save_state(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    State s;
    Operation *op;
    if (!load_state(d, &s) || !s.active || len > DB_MAX_VAL ||
        (len != 0 && val == NULL))
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof(*op));
    op->key = key;
    op->op = OP_PUT;
    op->len = (unsigned char)len;
    if (len != 0)
        memcpy(op->value, val, len);
    save_state(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    State s;
    Operation *op;
    if (!load_state(d, &s) || !s.active)
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof(*op));
    op->key = key;
    op->op = OP_DELETE;
    save_state(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    State s;
    const unsigned char *value = NULL;
    size_t len = 0;
    unsigned i;
    int at;
    if (out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;
    if (!load_state(d, &s) || (out == NULL && out_cap != 0))
        return -DB_EINVAL;
    if (s.active) {
        for (i = s.nops; i != 0; --i) {
            const Operation *op = &s.ops[i - 1];
            if (op->key != key)
                continue;
            if (op->op == OP_DELETE)
                return -DB_ENOENT;
            value = op->value;
            len = op->len;
            break;
        }
    }
    if (value == NULL) {
        at = find_record(s.records, s.count, key);
        if (at < 0)
            return -DB_ENOENT;
        value = s.records[at].value;
        len = s.records[at].len;
    }
    *out_len = len;
    if (out_cap < len || (len != 0 && out == NULL))
        return -DB_EINVAL;
    if (len != 0)
        memmove(out, value, len);
    return (long)len;
}

long db_count(db *d)
{
    State s;
    if (!load_state(d, &s))
        return -DB_EINVAL;
    return (long)s.count;
}

long db_seq(db *d)
{
    State s;
    if (!load_state(d, &s))
        return -DB_EINVAL;
    return (long)s.seq;
}

long db_commit(db *d)
{
    State s;
    Record next[DB_MAX_RECORDS];
    unsigned count, i;
    size_t needed, pos;
    uint32_t seq;
    unsigned char entry[DB_ENTRY_BYTES];
    int rc;
    if (!load_state(d, &s) || !s.active)
        return -DB_EINVAL;

    /* All fallible work precedes the first image write. A failed commit
     * retains the transaction and leaves the durable image unchanged. */
    memcpy(next, s.records, sizeof(next));
    count = s.count;
    rc = apply_operations(next, &count, s.ops, s.nops);
    if (rc != 0)
        return rc;
    needed = ((size_t)s.nops + 1) * DB_ENTRY_BYTES;
    if (needed > DB_IMAGE_BYTES - s.end || s.seq == UINT32_MAX ||
        (uintmax_t)s.seq >= (uintmax_t)LONG_MAX)
        return -DB_ENOSPC;
    seq = s.seq + 1;
    pos = s.end;

    /* Reclaim a recovered incomplete suffix, including any unused entries.
     * Publish the commit marker only after every operation is encoded. */
    memset(s.image + pos, 0, DB_IMAGE_BYTES - pos);
    for (i = 0; i < s.nops; ++i) {
        encode_entry(entry, seq, s.ops[i].op, s.ops[i].key,
                     s.ops[i].value, s.ops[i].len);
        memcpy(s.image + pos, entry, sizeof(entry));
        pos += DB_ENTRY_BYTES;
    }
    encode_entry(entry, seq, OP_COMMIT, 0, NULL, 0);
    memcpy(s.image + pos, entry, sizeof(entry));
    pos += DB_ENTRY_BYTES;

    memcpy(s.records, next, sizeof(next));
    s.count = count;
    s.seq = seq;
    s.end = pos;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof(s.ops));
    save_state(d, &s);
    return (long)seq;
}

int db_rollback(db *d)
{
    State s;
    if (!load_state(d, &s) || !s.active)
        return -DB_EINVAL;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof(s.ops));
    save_state(d, &s);
    return 0;
}
