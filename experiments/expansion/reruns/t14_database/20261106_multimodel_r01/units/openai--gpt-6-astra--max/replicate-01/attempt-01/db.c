#include "db.h"

#include <limits.h>
#include <string.h>

/* The public opaque buffer has byte alignment: copy, never cast, its state. */
typedef struct {
    uint32_t key;
    unsigned int len;
    unsigned char value[DB_MAX_VAL];
} record;

typedef struct {
    unsigned int kind;
    record item;
} operation;

typedef struct {
    unsigned char tag[8];
    unsigned char *image;
    size_t next;
    uint32_t sequence;
    unsigned int count;
    unsigned int nops;
    unsigned int active;
    record table[DB_MAX_RECORDS];
    operation ops[DB_MAX_OPS];
} state;

_Static_assert(sizeof(state) <= DB_STATE_BYTES, "database state is too large");

static const unsigned char state_tag[8] = {
    'K', 'V', 'S', 'T', 1, 0xa7, 0x5c, 0xe2
};

static int load_state(const db *d, state *s)
{
    if (d == NULL || memcmp(d->opaque, state_tag, sizeof state_tag) != 0)
        return -DB_EINVAL;
    memcpy(s, d->opaque, sizeof *s);
    if (s->image == NULL || s->count > DB_MAX_RECORDS ||
        s->nops > DB_MAX_OPS || s->active > 1 ||
        (!s->active && s->nops != 0) ||
        s->next < DB_HEADER_BYTES || s->next > DB_IMAGE_BYTES ||
        (s->next - DB_HEADER_BYTES) % DB_ENTRY_BYTES != 0)
        return -DB_EINVAL;
    return 0;
}

static void save_state(db *d, const state *s)
{
    memcpy(d->opaque, s, sizeof *s);
}

static int all_zero(const unsigned char *p, size_t n)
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

static void write_u32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static uint32_t entry_sum(const unsigned char *p)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < 36; ++i)
        sum += p[i];
    return sum;
}

static int valid_entry(const unsigned char *p)
{
    uint32_t id = read_u32(p);
    unsigned int len = p[5];
    if (id == 0)
        return 0;
#if LONG_MAX < UINT32_MAX
    if (id > (uint32_t)LONG_MAX)
        return 0;
#endif
    if (p[4] == 1) {
        if (len > DB_MAX_VAL)
            return 0;
    } else if (p[4] == 2 || p[4] == 3) {
        if (len != 0)
            return 0;
    } else {
        return 0;
    }
    if (!all_zero(p + 6, 2) || !all_zero(p + 40, 8) ||
        !all_zero(p + 12 + len, DB_MAX_VAL - len))
        return 0;
    return read_u32(p + 36) == entry_sum(p);
}

static void encode_entry(unsigned char *p, uint32_t id,
                         const operation *op)
{
    memset(p, 0, DB_ENTRY_BYTES);
    write_u32(p, id);
    if (op == NULL) {
        p[4] = 3;
    } else {
        p[4] = (unsigned char)op->kind;
        write_u32(p + 8, op->item.key);
        if (op->kind == 1) {
            p[5] = (unsigned char)op->item.len;
            if (op->item.len != 0)
                memcpy(p + 12, op->item.value, op->item.len);
        }
    }
    write_u32(p + 36, entry_sum(p));
}

static unsigned int find_record(const record *table, unsigned int count,
                                uint32_t key)
{
    unsigned int i;
    for (i = 0; i < count; ++i)
        if (table[i].key == key)
            return i;
    return count;
}

/* Evaluate the whole transaction before enforcing its final table capacity.
 * Extra scratch slots permit a replacement to insert before deleting a key. */
static int apply_ops(state *s)
{
    record work[DB_MAX_RECORDS + DB_MAX_OPS];
    unsigned int count = s->count;
    unsigned int i;
    memset(work, 0, sizeof work);
    memcpy(work, s->table, count * sizeof work[0]);
    for (i = 0; i < s->nops; ++i) {
        const operation *op = &s->ops[i];
        unsigned int at = find_record(work, count, op->item.key);
        if (op->kind == 2) {
            if (at != count) {
                --count;
                work[at] = work[count];
                memset(&work[count], 0, sizeof work[count]);
            }
        } else {
            if (at == count) {
                if (count == DB_MAX_RECORDS + DB_MAX_OPS)
                    return -DB_EFULL;
                ++count;
            }
            work[at] = op->item;
        }
    }
    if (count > DB_MAX_RECORDS)
        return -DB_EFULL;
    memset(s->table, 0, sizeof s->table);
    memcpy(s->table, work, count * sizeof work[0]);
    s->count = count;
    return 0;
}

/* A transaction is authoritative only when its commit marker is present.
 * Defer malformed-tail errors until a marker, including across zero gaps. */
static int recover(state *s)
{
    size_t offset;
    uint32_t pending_id = 0;
    int invalid = 0;
    for (offset = DB_HEADER_BYTES;
         offset + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         offset += DB_ENTRY_BYTES) {
        const unsigned char *p = s->image + offset;
        uint32_t id = read_u32(p);
        if (p[4] == 3) {
            if (invalid || !valid_entry(p) || id <= s->sequence ||
                (s->nops != 0 && id != pending_id))
                return -DB_ECORRUPT;
            if (apply_ops(s) != 0)
                return -DB_ECORRUPT;
            s->sequence = id;
            s->next = offset + DB_ENTRY_BYTES;
            s->nops = 0;
            pending_id = 0;
            invalid = 0;
        } else {
            operation *op;
            if (!valid_entry(p) || s->nops == DB_MAX_OPS) {
                invalid = 1;
                continue;
            }
            if (s->nops == 0)
                pending_id = id;
            if (id != pending_id || id <= s->sequence)
                invalid = 1;
            op = &s->ops[s->nops++];
            memset(op, 0, sizeof *op);
            op->kind = p[4];
            op->item.key = read_u32(p + 8);
            op->item.len = p[5];
            if (op->item.len != 0)
                memcpy(op->item.value, p + 12, op->item.len);
        }
    }
    /* Do not mutate the image merely to discard an uncommitted suffix. */
    s->nops = 0;
    memset(s->ops, 0, sizeof s->ops);
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    state s;
    int rc;
    if (d == NULL)
        return -DB_EINVAL;
    memset(d, 0, sizeof *d);
    if (image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;
    memset(&s, 0, sizeof s);
    s.image = image;
    s.next = DB_HEADER_BYTES;
    if (all_zero(image, DB_IMAGE_BYTES)) {
        memcpy(image, "KVDB", 4);
        image[4] = 1;
    } else {
        if (memcmp(image, "KVDB", 4) != 0 || image[4] != 1 ||
            image[5] != 0 || !all_zero(image + 6, 10))
            return -DB_ECORRUPT;
        rc = recover(&s);
        if (rc != 0)
            return rc;
    }
    memcpy(s.tag, state_tag, sizeof s.tag);
    save_state(d, &s);
    return 0;
}

int db_close(db *d)
{
    if (d == NULL)
        return -DB_EINVAL;
    memset(d, 0, sizeof *d);
    return 0;
}

int db_begin(db *d)
{
    state s;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (s.active)
        return -DB_EINVAL;
    s.active = 1;
    s.nops = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    state s;
    operation *op;
    int rc;
    if (len > DB_MAX_VAL || (len != 0 && val == NULL))
        return -DB_EINVAL;
    rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof *op);
    op->kind = 1;
    op->item.key = key;
    op->item.len = (unsigned int)len;
    if (len != 0)
        memcpy(op->item.value, val, len);
    save_state(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    state s;
    operation *op;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof *op);
    op->kind = 2;
    op->item.key = key;
    save_state(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    state s;
    const record *item = NULL;
    unsigned int i;
    int rc;
    if (out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;
    rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (s.active) {
        for (i = s.nops; i != 0; --i) {
            const operation *op = &s.ops[i - 1];
            if (op->item.key == key) {
                if (op->kind == 2)
                    return -DB_ENOENT;
                item = &op->item;
                break;
            }
        }
    }
    if (item == NULL) {
        i = find_record(s.table, s.count, key);
        if (i == s.count)
            return -DB_ENOENT;
        item = &s.table[i];
    }
    *out_len = item->len;
    if (out_cap < item->len || (item->len != 0 && out == NULL))
        return -DB_EINVAL;
    if (item->len != 0)
        memcpy(out, item->value, item->len);
    return (long)item->len;
}

long db_count(db *d)
{
    state s;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    return (long)s.count;
}

long db_seq(db *d)
{
    state s;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    return (long)s.sequence;
}

long db_commit(db *d)
{
    state s;
    unsigned char entry[DB_ENTRY_BYTES];
    uint32_t id;
    size_t required;
    unsigned int i;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    rc = apply_ops(&s);
    if (rc != 0)
        return rc;
    required = ((size_t)s.nops + 1) * DB_ENTRY_BYTES;
    if (required > DB_IMAGE_BYTES - s.next || s.sequence == UINT32_MAX)
        return -DB_ENOSPC;
#if LONG_MAX < UINT32_MAX
    if (s.sequence >= (uint32_t)LONG_MAX)
        return -DB_ENOSPC;
#endif
    id = s.sequence + 1;

    /* All fallible work precedes image writes. Clear an old incomplete suffix
     * before reusing it, so a shorter replacement cannot expose stale entries. */
    memset(s.image + s.next, 0, DB_IMAGE_BYTES - s.next);
    for (i = 0; i < s.nops; ++i) {
        encode_entry(entry, id, &s.ops[i]);
        memcpy(s.image + s.next, entry, sizeof entry);
        s.next += DB_ENTRY_BYTES;
    }
    /* Publish the commit marker only after all of this transaction's ops. */
    encode_entry(entry, id, NULL);
    memcpy(s.image + s.next, entry, sizeof entry);
    s.next += DB_ENTRY_BYTES;
    s.sequence = id;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return (long)id;
}

int db_rollback(db *d)
{
    state s;
    int rc = load_state(d, &s);
    if (rc != 0)
        return rc;
    if (!s.active)
        return -DB_EINVAL;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return 0;
}
