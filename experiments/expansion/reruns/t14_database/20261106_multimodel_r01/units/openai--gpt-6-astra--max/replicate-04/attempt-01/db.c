#include "db.h"

#include <limits.h>
#include <string.h>

/* The public byte array need not have pointer or uint32_t alignment.  Private
 * state is therefore always copied to and from an aligned automatic object. */
typedef struct {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} record;

typedef struct {
    uint32_t key;
    unsigned char op;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} operation;

typedef struct {
    unsigned char cookie[8];
    unsigned char *image;
    size_t append;
    size_t count;
    size_t nops;
    uint32_t sequence;
    unsigned int active;
    record table[DB_MAX_RECORDS];
    operation ops[DB_MAX_OPS];
} state;

static const unsigned char open_cookie[8] = {
    'K', 'V', 'S', 'T', 0x31, 0xa6, 0x5c, 0xe9
};

_Static_assert(sizeof(state) <= DB_STATE_BYTES, "private state does not fit");
_Static_assert(DB_MAX_VAL <= 255, "value length does not fit the image");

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

static uint32_t checksum(const unsigned char *p)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < 36; ++i)
        sum += p[i];
    return sum;
}

static int load_state(const db *d, state *s)
{
    if (d == NULL || memcmp(d->opaque, open_cookie, sizeof open_cookie) != 0)
        return -DB_EINVAL;
    memcpy(s, d->opaque, sizeof *s);
    if (s->image == NULL || s->count > DB_MAX_RECORDS ||
        s->nops > DB_MAX_OPS || s->active > 1 ||
        (!s->active && s->nops != 0) ||
        s->append < DB_HEADER_BYTES || s->append > DB_IMAGE_BYTES ||
        (s->append - DB_HEADER_BYTES) % DB_ENTRY_BYTES != 0)
        return -DB_EINVAL;
    return 0;
}

static void save_state(db *d, const state *s)
{
    memcpy(d->opaque, s, sizeof *s);
}

static size_t find_record(const record *table, size_t count, uint32_t key)
{
    size_t i;
    for (i = 0; i < count; ++i)
        if (table[i].key == key)
            return i;
    return count;
}

static int is_last_operation(const operation *ops, size_t n, size_t index)
{
    size_t i;
    for (i = index + 1; i < n; ++i)
        if (ops[i].key == ops[index].key)
            return 0;
    return 1;
}

/* Only the final write to each key matters.  Removing final deletes first
 * permits an atomic replacement in a full table regardless of staging order.
 * Callers use a private scratch table so failure never changes live state. */
static int apply_operations(record *table, size_t *count,
                            const operation *ops, size_t n)
{
    size_t i, pos;
    for (i = 0; i < n; ++i) {
        if (ops[i].op != 2 || !is_last_operation(ops, n, i))
            continue;
        pos = find_record(table, *count, ops[i].key);
        if (pos != *count) {
            --*count;
            if (pos != *count)
                table[pos] = table[*count];
            memset(&table[*count], 0, sizeof table[*count]);
        }
    }
    for (i = 0; i < n; ++i) {
        if (ops[i].op != 1 || !is_last_operation(ops, n, i))
            continue;
        pos = find_record(table, *count, ops[i].key);
        if (pos == *count) {
            if (*count == DB_MAX_RECORDS)
                return -DB_EFULL;
            ++*count;
        }
        memset(&table[pos], 0, sizeof table[pos]);
        table[pos].key = ops[i].key;
        table[pos].len = ops[i].len;
        memcpy(table[pos].value, ops[i].value, ops[i].len);
    }
    return 0;
}

static int valid_entry(const unsigned char *p)
{
    unsigned int op = p[4], len = p[5];
    if (read_u32(p) == 0 || op < 1 || op > 3 || len > DB_MAX_VAL ||
        (op != 1 && len != 0) || p[6] != 0 || p[7] != 0 ||
        !all_zero(p + 12 + len, DB_MAX_VAL - len) ||
        !all_zero(p + 40, 8) || read_u32(p + 36) != checksum(p))
        return 0;
    return 1;
}

/* Invalid or incomplete uncommitted suffixes are not applied.  Validation is
 * deferred until a commit marker, so a torn operation at the tail is harmless.
 * A hole followed by a commit is corruption, not an end-of-log shortcut. */
static int recover(state *s)
{
    operation pending[DB_MAX_OPS];
    size_t offset, n = 0;
    uint32_t transaction = 0;
    int started = 0, bad = 0, hole = 0;

    memset(pending, 0, sizeof pending);
    for (offset = DB_HEADER_BYTES;
         offset + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         offset += DB_ENTRY_BYTES) {
        const unsigned char *p = s->image + offset;
        uint32_t id;
        int valid;

        if (all_zero(p, DB_ENTRY_BYTES)) {
            hole = 1;
            continue;
        }
        id = read_u32(p);
        valid = valid_entry(p);
        if (!started) {
            transaction = id;
            started = 1;
        }
        if (hole || !valid || id != transaction || id <= s->sequence)
            bad = 1;

        if (p[4] == 3) {
            if (bad || (uintmax_t)id > (uintmax_t)LONG_MAX ||
                apply_operations(s->table, &s->count, pending, n) != 0)
                return -DB_ECORRUPT;
            s->sequence = id;
            s->append = offset + DB_ENTRY_BYTES;
            n = 0;
            started = 0;
            bad = 0;
            memset(pending, 0, sizeof pending);
        } else {
            if (n == DB_MAX_OPS) {
                bad = 1;
            } else {
                if (valid) {
                    pending[n].key = read_u32(p + 8);
                    pending[n].op = p[4];
                    pending[n].len = p[5];
                    memcpy(pending[n].value, p + 12, p[5]);
                }
                ++n;
            }
        }
    }
    return 0;
}

static void write_entry(unsigned char *p, uint32_t id,
                        const operation *op)
{
    memset(p, 0, DB_ENTRY_BYTES);
    write_u32(p, id);
    if (op != NULL) {
        p[4] = op->op;
        p[5] = op->len;
        write_u32(p + 8, op->key);
        memcpy(p + 12, op->value, op->len);
    } else {
        p[4] = 3;
    }
    write_u32(p + 36, checksum(p));
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    state s;
    uintptr_t state_address, image_address;
    int fresh, result;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES)
        return -DB_EINVAL;
    /* State and durable image must be separate objects. */
    state_address = (uintptr_t)(void *)d;
    image_address = (uintptr_t)(void *)image;
    if (state_address <= image_address
            ? image_address - state_address < sizeof *d
            : state_address - image_address < DB_IMAGE_BYTES)
        return -DB_EINVAL;

    memset(d->opaque, 0, sizeof d->opaque);
    memset(&s, 0, sizeof s);
    s.image = image;
    s.append = DB_HEADER_BYTES;
    fresh = all_zero(image, DB_IMAGE_BYTES);
    if (!fresh) {
        if (memcmp(image, "KVDB", 4) != 0 || image[4] != 1 ||
            image[5] != 0 || !all_zero(image + 6, 10))
            return -DB_ECORRUPT;
        result = recover(&s);
        if (result != 0)
            return result;
    } else {
        memcpy(image, "KVDB", 4);
        image[4] = 1;
    }
    memcpy(s.cookie, open_cookie, sizeof open_cookie);
    save_state(d, &s);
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
    state s;
    if (load_state(d, &s) != 0 || s.active)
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
    if (len > DB_MAX_VAL || (len != 0 && val == NULL) ||
        load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof *op);
    op->key = key;
    op->op = 1;
    op->len = (unsigned char)len;
    if (len != 0)
        memcpy(op->value, val, len);
    save_state(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    state s;
    operation *op;
    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    if (s.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &s.ops[s.nops++];
    memset(op, 0, sizeof *op);
    op->key = key;
    op->op = 2;
    save_state(d, &s);
    return 0;
}

static long copy_value(const unsigned char *value, size_t len,
                       unsigned char *out, size_t out_cap, size_t *out_len)
{
    *out_len = len;
    if (out_cap < len || (len != 0 && out == NULL))
        return -DB_EINVAL;
    if (len != 0)
        memcpy(out, value, len);
    return (long)len;
}

long db_get(db *d, uint32_t key, unsigned char *out,
            size_t out_cap, size_t *out_len)
{
    state s;
    size_t i;
    if (out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;
    if (load_state(d, &s) != 0)
        return -DB_EINVAL;
    if (s.active) {
        for (i = s.nops; i != 0; --i) {
            const operation *op = &s.ops[i - 1];
            if (op->key != key)
                continue;
            if (op->op == 2)
                return -DB_ENOENT;
            return copy_value(op->value, op->len, out, out_cap, out_len);
        }
    }
    i = find_record(s.table, s.count, key);
    if (i == s.count)
        return -DB_ENOENT;
    return copy_value(s.table[i].value, s.table[i].len, out, out_cap, out_len);
}

long db_count(db *d)
{
    state s;
    if (load_state(d, &s) != 0)
        return -DB_EINVAL;
    return (long)s.count;
}

long db_seq(db *d)
{
    state s;
    if (load_state(d, &s) != 0)
        return -DB_EINVAL;
    return (long)s.sequence;
}

long db_commit(db *d)
{
    state s;
    size_t bytes, offset, i;
    uint32_t next;
    int result;

    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    result = apply_operations(s.table, &s.count, s.ops, s.nops);
    if (result != 0)
        return result;
    bytes = (s.nops + 1) * DB_ENTRY_BYTES;
    if (bytes > DB_IMAGE_BYTES - s.append || s.sequence == UINT32_MAX ||
        (uintmax_t)s.sequence >= (uintmax_t)LONG_MAX)
        return -DB_ENOSPC;

    next = s.sequence + 1;
    offset = s.append;
    /* All failure checks precede image writes.  Clear only the uncommitted
     * suffix, so old incomplete transactions cannot reappear after a reopen. */
    memset(s.image + offset, 0, DB_IMAGE_BYTES - offset);
    for (i = 0; i < s.nops; ++i) {
        write_entry(s.image + offset, next, &s.ops[i]);
        offset += DB_ENTRY_BYTES;
    }
    /* Publish the commit marker only after the transaction's operations. */
    write_entry(s.image + offset, next, NULL);
    s.append = offset + DB_ENTRY_BYTES;
    s.sequence = next;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return (long)next;
}

int db_rollback(db *d)
{
    state s;
    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    s.active = 0;
    s.nops = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return 0;
}
