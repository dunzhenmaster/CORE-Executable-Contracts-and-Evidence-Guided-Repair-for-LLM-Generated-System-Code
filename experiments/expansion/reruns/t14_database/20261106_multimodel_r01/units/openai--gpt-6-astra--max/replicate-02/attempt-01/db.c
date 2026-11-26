#include "db.h"

#include <string.h>

/* The public object has byte alignment.  Copy its representation rather than
 * casting opaque to a pointer to an alignment-sensitive private structure. */
typedef struct {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_record;

typedef struct {
    unsigned int count;
    db_record records[DB_MAX_RECORDS];
} db_table;

typedef struct {
    uint32_t key;
    unsigned char kind;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_operation;

typedef struct {
    unsigned char tag[8];
    unsigned char *image;
    size_t end;
    uint32_t sequence;
    unsigned int active;
    unsigned int nops;
    db_table table;
    db_operation ops[DB_MAX_OPS];
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "private state is too large");

static const unsigned char open_tag[8] = {
    'T', '1', '4', 'D', 'B', 'v', '1', 0xa5
};

static int bytes_zero(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        if (p[i] != 0)
            return 0;
    }
    return 1;
}

static uint32_t read_u32(const unsigned char *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_u32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static uint32_t entry_sum(const unsigned char *entry)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < 36; ++i)
        sum += entry[i];
    return sum;
}

static int entry_valid(const unsigned char *entry)
{
    unsigned int kind = entry[4];
    unsigned int len = entry[5];

    if (read_u32(entry) == 0 || kind < 1 || kind > 3)
        return 0;
    if (len > DB_MAX_VAL || (kind != 1 && len != 0))
        return 0;
    if (!bytes_zero(entry + 6, 2) || !bytes_zero(entry + 40, 8))
        return 0;
    if (!bytes_zero(entry + 12 + len, DB_MAX_VAL - len))
        return 0;
    return read_u32(entry + 36) == entry_sum(entry);
}

static void write_entry(unsigned char *where, uint32_t sequence,
                        unsigned char kind, uint32_t key,
                        const unsigned char *value, unsigned char len)
{
    unsigned char entry[DB_ENTRY_BYTES] = {0};

    write_u32(entry, sequence);
    entry[4] = kind;
    entry[5] = len;
    write_u32(entry + 8, key);
    if (len != 0)
        memcpy(entry + 12, value, len);
    write_u32(entry + 36, entry_sum(entry));
    memcpy(where, entry, sizeof entry);
}

static int load_state(const db *d, db_state *state)
{
    if (d == NULL || memcmp(d->opaque, open_tag, sizeof open_tag) != 0)
        return 0;
    memcpy(state, d->opaque, sizeof *state);
    if (state->image == NULL || state->active > 1 ||
        state->nops > DB_MAX_OPS || state->table.count > DB_MAX_RECORDS ||
        state->end < DB_HEADER_BYTES || state->end > DB_IMAGE_BYTES ||
        (state->end - DB_HEADER_BYTES) % DB_ENTRY_BYTES != 0)
        return 0;
    return 1;
}

static void save_state(db *d, const db_state *state)
{
    memcpy(d->opaque, state, sizeof *state);
}

static int record_index(const db_table *table, uint32_t key)
{
    unsigned int i;
    for (i = 0; i < table->count; ++i) {
        if (table->records[i].key == key)
            return (int)i;
    }
    return -1;
}

static int last_operation(const db_operation *ops, unsigned int n,
                          unsigned int index)
{
    unsigned int i;
    for (i = index + 1; i < n; ++i) {
        if (ops[i].key == ops[index].key)
            return 0;
    }
    return 1;
}

/* Only the final operation on each key matters.  Apply final deletes first so
 * a transaction can replace a key in a full table, in either staging order.
 * The caller supplies a private candidate table; failures never affect the
 * committed table.  Deleting a nonexistent key is a staged, harmless no-op. */
static int apply_operations(db_table *table, const db_operation *ops,
                            unsigned int n)
{
    unsigned int i;
    int index;

    for (i = 0; i < n; ++i) {
        if (ops[i].kind != 2 || !last_operation(ops, n, i))
            continue;
        index = record_index(table, ops[i].key);
        if (index >= 0) {
            --table->count;
            if ((unsigned int)index != table->count)
                table->records[index] = table->records[table->count];
            memset(&table->records[table->count], 0,
                   sizeof table->records[table->count]);
        }
    }
    for (i = 0; i < n; ++i) {
        db_record *record;
        if (ops[i].kind != 1 || !last_operation(ops, n, i))
            continue;
        index = record_index(table, ops[i].key);
        if (index < 0) {
            if (table->count == DB_MAX_RECORDS)
                return -DB_EFULL;
            index = (int)table->count++;
        }
        record = &table->records[index];
        memset(record, 0, sizeof *record);
        record->key = ops[i].key;
        record->len = ops[i].len;
        if (record->len != 0)
            memcpy(record->value, ops[i].value, record->len);
    }
    return 0;
}

/* Validate each complete transaction before making any of it visible.  A
 * trailing transaction without a commit marker is ignored, including a torn
 * operation.  A malformed entry or a hole before a commit is corruption. */
static int recover(db_state *state)
{
    size_t offset;
    unsigned int pending = 0;
    int bad = 0;
    int hole = 0;

    for (offset = DB_HEADER_BYTES;
         offset + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         offset += DB_ENTRY_BYTES) {
        const unsigned char *entry = state->image + offset;
        uint32_t sequence;
        int valid;

        if (bytes_zero(entry, DB_ENTRY_BYTES)) {
            hole = 1;
            continue;
        }
        sequence = read_u32(entry);
        valid = entry_valid(entry);
        if (hole || !valid || sequence != state->sequence + 1)
            bad = 1;

        if (entry[4] == 3) {
            db_table candidate;
            if (bad)
                return -DB_ECORRUPT;
            candidate = state->table;
            if (apply_operations(&candidate, state->ops, pending) != 0)
                return -DB_ECORRUPT;
            state->table = candidate;
            state->sequence = sequence;
            state->end = offset + DB_ENTRY_BYTES;
            pending = 0;
            bad = 0;
            hole = 0;
        } else {
            if (pending == DB_MAX_OPS) {
                bad = 1;
            } else {
                db_operation *op = &state->ops[pending++];
                memset(op, 0, sizeof *op);
                if (valid) {
                    op->key = read_u32(entry + 8);
                    op->kind = entry[4];
                    op->len = entry[5];
                    memcpy(op->value, entry + 12, DB_MAX_VAL);
                }
            }
        }
    }
    memset(state->ops, 0, sizeof state->ops);
    state->nops = 0;
    state->active = 0;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state state;
    uintptr_t state_address;
    uintptr_t image_address;
    int result;

    if (d == NULL)
        return -DB_EINVAL;
    if (image == NULL || image_len < DB_IMAGE_BYTES) {
        memset(d->opaque, 0, sizeof d->opaque);
        return -DB_EINVAL;
    }
    /* State and durable storage must not overwrite one another.  Subtraction
     * avoids overflow when checking the two address ranges. */
    state_address = (uintptr_t)(void *)d;
    image_address = (uintptr_t)(void *)image;
    if ((state_address <= image_address &&
         image_address - state_address < sizeof *d) ||
        (image_address < state_address &&
         state_address - image_address < DB_IMAGE_BYTES))
        return -DB_EINVAL;

    memset(d->opaque, 0, sizeof d->opaque);
    memset(&state, 0, sizeof state);
    memcpy(state.tag, open_tag, sizeof open_tag);
    state.image = image;
    state.end = DB_HEADER_BYTES;

    /* The advertised image is fixed size; a larger supplied buffer is allowed
     * but only its first DB_IMAGE_BYTES bytes belong to this database. */
    if (bytes_zero(image, DB_IMAGE_BYTES)) {
        memcpy(image, "KVDB", 4);
        image[4] = 1;
    } else {
        if (memcmp(image, "KVDB", 4) != 0 || image[4] != 1 ||
            image[5] != 0 || !bytes_zero(image + 6, 10))
            return -DB_ECORRUPT;
        result = recover(&state);
        if (result != 0)
            return result;
    }
    save_state(d, &state);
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
    db_state state;
    if (!load_state(d, &state) || state.active)
        return -DB_EINVAL;
    state.active = 1;
    state.nops = 0;
    memset(state.ops, 0, sizeof state.ops);
    save_state(d, &state);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state state;
    db_operation *op;

    if (!load_state(d, &state) || !state.active || len > DB_MAX_VAL ||
        (len != 0 && val == NULL))
        return -DB_EINVAL;
    if (state.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &state.ops[state.nops++];
    memset(op, 0, sizeof *op);
    op->kind = 1;
    op->key = key;
    op->len = (unsigned char)len;
    if (len != 0)
        memcpy(op->value, val, len);
    save_state(d, &state);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state state;
    db_operation *op;

    if (!load_state(d, &state) || !state.active)
        return -DB_EINVAL;
    if (state.nops == DB_MAX_OPS)
        return -DB_EFULL;
    op = &state.ops[state.nops++];
    memset(op, 0, sizeof *op);
    op->kind = 2;
    op->key = key;
    save_state(d, &state);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state state;
    const unsigned char *value = NULL;
    size_t len = 0;
    unsigned int i;
    int index;
    int found = 0;

    if (out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;
    if (!load_state(d, &state) || (out == NULL && out_cap != 0))
        return -DB_EINVAL;

    if (state.active) {
        for (i = state.nops; i != 0; --i) {
            const db_operation *op = &state.ops[i - 1];
            if (op->key != key)
                continue;
            if (op->kind == 2)
                return -DB_ENOENT;
            value = op->value;
            len = op->len;
            found = 1;
            break;
        }
    }
    if (!found) {
        index = record_index(&state.table, key);
        if (index < 0)
            return -DB_ENOENT;
        value = state.table.records[index].value;
        len = state.table.records[index].len;
    }
    *out_len = len;
    if (out_cap < len || (len != 0 && out == NULL))
        return -DB_EINVAL;
    if (len != 0)
        memcpy(out, value, len);
    return (long)len;
}

long db_count(db *d)
{
    db_state state;
    if (!load_state(d, &state))
        return -DB_EINVAL;
    return (long)state.table.count;
}

long db_seq(db *d)
{
    db_state state;
    if (!load_state(d, &state))
        return -DB_EINVAL;
    return (long)state.sequence;
}

long db_commit(db *d)
{
    db_state state;
    db_table candidate;
    size_t needed;
    size_t offset;
    uint32_t sequence;
    unsigned int i;
    int result;

    if (!load_state(d, &state) || !state.active)
        return -DB_EINVAL;
    candidate = state.table;
    result = apply_operations(&candidate, state.ops, state.nops);
    if (result != 0)
        return result;
    needed = ((size_t)state.nops + 1) * DB_ENTRY_BYTES;
    if (needed > DB_IMAGE_BYTES - state.end)
        return -DB_ENOSPC;
    sequence = state.sequence + 1;

    /* All fallible work precedes the first image write.  Discard any abandoned
     * recovery tail first, then write the operations and finally their commit
     * marker.  Already committed entries are never changed. */
    memset(state.image + state.end, 0, DB_IMAGE_BYTES - state.end);
    offset = state.end;
    for (i = 0; i < state.nops; ++i) {
        const db_operation *op = &state.ops[i];
        write_entry(state.image + offset, sequence, op->kind, op->key,
                    op->value, op->len);
        offset += DB_ENTRY_BYTES;
    }
    write_entry(state.image + offset, sequence, 3, 0, NULL, 0);

    state.table = candidate;
    state.end += needed;
    state.sequence = sequence;
    state.active = 0;
    state.nops = 0;
    memset(state.ops, 0, sizeof state.ops);
    save_state(d, &state);
    return (long)sequence;
}

int db_rollback(db *d)
{
    db_state state;
    if (!load_state(d, &state) || !state.active)
        return -DB_EINVAL;
    state.active = 0;
    state.nops = 0;
    memset(state.ops, 0, sizeof state.ops);
    save_state(d, &state);
    return 0;
}
