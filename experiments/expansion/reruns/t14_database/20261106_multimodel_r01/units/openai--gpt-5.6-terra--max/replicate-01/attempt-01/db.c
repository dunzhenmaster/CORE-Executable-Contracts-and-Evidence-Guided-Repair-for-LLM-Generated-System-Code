#include "db.h"

#include <string.h>

#define DB_ENTRY_PUT    1u
#define DB_ENTRY_DELETE 2u
#define DB_ENTRY_COMMIT 3u

#define DB_LOG_ENTRIES ((DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES)
#define DB_STATE_MAGIC 0x4b564431u

typedef struct db_record {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_record;

typedef struct db_op {
    uint32_t key;
    unsigned char kind;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_op;

typedef struct db_state {
    uint32_t magic;
    uint32_t magic_inverse;
    unsigned char *image;
    size_t image_len;
    uint32_t seq;
    uint32_t log_entries;
    uint32_t count;
    uint32_t active;
    uint32_t op_count;
    db_record records[DB_MAX_RECORDS];
    db_op ops[DB_MAX_OPS];
} db_state;

typedef char db_state_must_fit[
    (sizeof(db_state) <= DB_STATE_BYTES) ? 1 : -1
];

static uint32_t load_le32(const unsigned char *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void store_le32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static int bytes_are_zero(const unsigned char *p, size_t count)
{
    size_t i;

    for (i = 0; i < count; ++i) {
        if (p[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static uint32_t entry_checksum(const unsigned char *entry)
{
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < 36; ++i) {
        sum += (uint32_t)entry[i];
    }
    return sum;
}

static int entry_is_zero(const unsigned char *entry)
{
    return bytes_are_zero(entry, DB_ENTRY_BYTES);
}

static void clear_log_from(unsigned char *image, uint32_t first_entry)
{
    uint32_t i;

    for (i = first_entry; i < (uint32_t)DB_LOG_ENTRIES; ++i) {
        memset(image + DB_HEADER_BYTES + (size_t)i * DB_ENTRY_BYTES,
               0, DB_ENTRY_BYTES);
    }
}

static void write_header(unsigned char *image)
{
    memset(image, 0, DB_HEADER_BYTES);
    image[0] = (unsigned char)'K';
    image[1] = (unsigned char)'V';
    image[2] = (unsigned char)'D';
    image[3] = (unsigned char)'B';
    image[4] = 1;
}

static int header_is_valid(const unsigned char *image)
{
    if (image[0] != (unsigned char)'K' ||
        image[1] != (unsigned char)'V' ||
        image[2] != (unsigned char)'D' ||
        image[3] != (unsigned char)'B' ||
        image[4] != 1 || image[5] != 0) {
        return 0;
    }
    return bytes_are_zero(image + 6, DB_HEADER_BYTES - 6);
}

static int image_is_all_zero(const unsigned char *image)
{
    return bytes_are_zero(image, DB_IMAGE_BYTES);
}

static void state_clear(db *d)
{
    memset(d->opaque, 0, sizeof d->opaque);
}

static void state_store(db *d, const db_state *state)
{
    memset(d->opaque, 0, sizeof d->opaque);
    memcpy(d->opaque, state, sizeof *state);
}

static int state_load_open(const db *d, db_state *state)
{
    uint32_t i;

    if (d == NULL || state == NULL) {
        return 0;
    }

    memcpy(state, d->opaque, sizeof *state);
    if (state->magic != DB_STATE_MAGIC ||
        state->magic_inverse != (uint32_t)~DB_STATE_MAGIC ||
        state->image == NULL || state->image_len < DB_IMAGE_BYTES ||
        state->log_entries > (uint32_t)DB_LOG_ENTRIES ||
        state->seq > (uint32_t)DB_LOG_ENTRIES ||
        state->seq > state->log_entries ||
        state->count > DB_MAX_RECORDS ||
        state->active > 1 || state->op_count > DB_MAX_OPS ||
        (state->active == 0 && state->op_count != 0)) {
        return 0;
    }

    for (i = 0; i < state->count; ++i) {
        if (state->records[i].len > DB_MAX_VAL) {
            return 0;
        }
    }
    for (i = 0; i < state->op_count; ++i) {
        if ((state->ops[i].kind != DB_ENTRY_PUT &&
             state->ops[i].kind != DB_ENTRY_DELETE) ||
            state->ops[i].len > DB_MAX_VAL ||
            (state->ops[i].kind == DB_ENTRY_DELETE &&
             state->ops[i].len != 0)) {
            return 0;
        }
    }

    return 1;
}

static int table_find(const db_record *records, uint32_t count, uint32_t key)
{
    uint32_t i;

    for (i = 0; i < count; ++i) {
        if (records[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static void table_remove(db_record *records, uint32_t *count, uint32_t index)
{
    uint32_t i;

    for (i = index + 1; i < *count; ++i) {
        records[i - 1] = records[i];
    }
    --*count;
    memset(&records[*count], 0, sizeof records[*count]);
}

static int operation_is_final(const db_op *ops, uint32_t count, uint32_t index)
{
    uint32_t i;

    for (i = index + 1; i < count; ++i) {
        if (ops[i].key == ops[index].key) {
            return 0;
        }
    }
    return 1;
}

/* Apply a transaction by its final operation for each key, atomically. */
static int apply_operations(db_state *state, const db_op *ops, uint32_t count)
{
    db_record next[DB_MAX_RECORDS];
    uint32_t next_count = state->count;
    uint32_t i;

    memset(next, 0, sizeof next);
    if (next_count != 0) {
        memcpy(next, state->records, (size_t)next_count * sizeof next[0]);
    }

    /* Final deletes run first, so a transaction can replace a full table. */
    for (i = 0; i < count; ++i) {
        int index;

        if (!operation_is_final(ops, count, i)) {
            continue;
        }
        if (ops[i].kind != DB_ENTRY_DELETE) {
            continue;
        }
        index = table_find(next, next_count, ops[i].key);
        if (index >= 0) {
            table_remove(next, &next_count, (uint32_t)index);
        }
    }

    for (i = 0; i < count; ++i) {
        int index;

        if (!operation_is_final(ops, count, i)) {
            continue;
        }
        if (ops[i].kind != DB_ENTRY_PUT) {
            continue;
        }

        index = table_find(next, next_count, ops[i].key);
        if (index < 0) {
            if (next_count == DB_MAX_RECORDS) {
                return -DB_EFULL;
            }
            index = (int)next_count;
            ++next_count;
            memset(&next[index], 0, sizeof next[index]);
            next[index].key = ops[i].key;
        }
        next[index].len = ops[i].len;
        memset(next[index].value, 0, sizeof next[index].value);
        if (ops[i].len != 0) {
            memcpy(next[index].value, ops[i].value, ops[i].len);
        }
    }

    memcpy(state->records, next, sizeof next);
    state->count = next_count;
    return 0;
}

static int parse_entry(const unsigned char *entry, uint32_t *transaction_id,
                       db_op *operation)
{
    unsigned char kind;
    unsigned char len;

    if (load_le32(entry + 36) != entry_checksum(entry) ||
        entry[6] != 0 || entry[7] != 0 ||
        !bytes_are_zero(entry + 40, 8)) {
        return 0;
    }

    *transaction_id = load_le32(entry);
    if (*transaction_id == 0) {
        return 0;
    }

    kind = entry[4];
    len = entry[5];
    if (kind != DB_ENTRY_PUT && kind != DB_ENTRY_DELETE &&
        kind != DB_ENTRY_COMMIT) {
        return 0;
    }
    if (kind == DB_ENTRY_PUT) {
        if (len > DB_MAX_VAL) {
            return 0;
        }
    } else if (len != 0) {
        return 0;
    }
    if (!bytes_are_zero(entry + 12 + len, DB_MAX_VAL - len)) {
        return 0;
    }

    memset(operation, 0, sizeof *operation);
    operation->key = load_le32(entry + 8);
    operation->kind = kind;
    operation->len = len;
    if (kind == DB_ENTRY_PUT && len != 0) {
        memcpy(operation->value, entry + 12, len);
    }
    return 1;
}

static void write_entry(unsigned char *entry, uint32_t transaction_id,
                        const db_op *operation)
{
    memset(entry, 0, DB_ENTRY_BYTES);
    store_le32(entry, transaction_id);
    entry[4] = operation->kind;
    entry[5] = operation->len;
    store_le32(entry + 8, operation->key);
    if (operation->kind == DB_ENTRY_PUT && operation->len != 0) {
        memcpy(entry + 12, operation->value, operation->len);
    }
    store_le32(entry + 36, entry_checksum(entry));
}

/* Rebuild committed state and discard a final, unterminated transaction. */
static int recover_image(db_state *state)
{
    db_op pending[DB_MAX_OPS];
    uint32_t pending_count = 0;
    uint32_t expected_id = 1;
    uint32_t committed_entries = 0;
    int group_bad = 0;
    uint32_t slot;

    memset(pending, 0, sizeof pending);
    for (slot = 0; slot < (uint32_t)DB_LOG_ENTRIES; ++slot) {
        const unsigned char *entry = state->image + DB_HEADER_BYTES +
                                     (size_t)slot * DB_ENTRY_BYTES;
        db_op operation;
        uint32_t transaction_id = 0;
        int valid;

        if (entry_is_zero(entry)) {
            uint32_t later;

            for (later = slot + 1; later < (uint32_t)DB_LOG_ENTRIES; ++later) {
                const unsigned char *following = state->image + DB_HEADER_BYTES +
                    (size_t)later * DB_ENTRY_BYTES;
                if (!entry_is_zero(following)) {
                    return -DB_ECORRUPT;
                }
            }
            clear_log_from(state->image, committed_entries);
            state->log_entries = committed_entries;
            state->seq = expected_id - 1;
            return 0;
        }

        valid = parse_entry(entry, &transaction_id, &operation);
        if (entry[4] == DB_ENTRY_COMMIT) {
            if (!valid || operation.kind != DB_ENTRY_COMMIT ||
                transaction_id != expected_id || group_bad) {
                return -DB_ECORRUPT;
            }
            if (apply_operations(state, pending, pending_count) != 0) {
                return -DB_ECORRUPT;
            }
            committed_entries = slot + 1;
            state->log_entries = committed_entries;
            state->seq = expected_id;
            ++expected_id;
            pending_count = 0;
            group_bad = 0;
            continue;
        }

        if (!valid || transaction_id != expected_id ||
            (operation.kind != DB_ENTRY_PUT &&
             operation.kind != DB_ENTRY_DELETE) ||
            pending_count >= DB_MAX_OPS) {
            group_bad = 1;
        } else {
            pending[pending_count] = operation;
            ++pending_count;
        }
    }

    clear_log_from(state->image, committed_entries);
    state->log_entries = committed_entries;
    state->seq = expected_id - 1;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state state;
    int result;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    state_clear(d);
    memset(&state, 0, sizeof state);
    state.magic = DB_STATE_MAGIC;
    state.magic_inverse = (uint32_t)~DB_STATE_MAGIC;
    state.image = image;
    state.image_len = image_len;

    if (image_is_all_zero(image)) {
        write_header(image);
        state_store(d, &state);
        return 0;
    }
    if (!header_is_valid(image)) {
        return -DB_ECORRUPT;
    }

    result = recover_image(&state);
    if (result != 0) {
        return result;
    }
    state_store(d, &state);
    return 0;
}

int db_close(db *d)
{
    db_state state;

    if (!state_load_open(d, &state)) {
        return -DB_EINVAL;
    }
    state_clear(d);
    return 0;
}

int db_begin(db *d)
{
    db_state state;

    if (!state_load_open(d, &state) || state.active != 0) {
        return -DB_EINVAL;
    }
    state.active = 1;
    state.op_count = 0;
    memset(state.ops, 0, sizeof state.ops);
    state_store(d, &state);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state state;
    db_op *operation;

    if (!state_load_open(d, &state) || state.active == 0 ||
        len > DB_MAX_VAL || (len != 0 && val == NULL)) {
        return -DB_EINVAL;
    }
    if (state.op_count == DB_MAX_OPS) {
        return -DB_EFULL;
    }

    operation = &state.ops[state.op_count];
    memset(operation, 0, sizeof *operation);
    operation->key = key;
    operation->kind = DB_ENTRY_PUT;
    operation->len = (unsigned char)len;
    if (len != 0) {
        memcpy(operation->value, val, len);
    }
    ++state.op_count;
    state_store(d, &state);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state state;
    db_op *operation;

    if (!state_load_open(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if (state.op_count == DB_MAX_OPS) {
        return -DB_EFULL;
    }

    operation = &state.ops[state.op_count];
    memset(operation, 0, sizeof *operation);
    operation->key = key;
    operation->kind = DB_ENTRY_DELETE;
    ++state.op_count;
    state_store(d, &state);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state state;
    uint32_t i;
    int index;
    const db_record *record;

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (out_len == NULL || !state_load_open(d, &state) ||
        (out == NULL && out_cap != 0)) {
        return -DB_EINVAL;
    }

    for (i = state.op_count; i != 0; --i) {
        const db_op *operation = &state.ops[i - 1];

        if (operation->key != key) {
            continue;
        }
        if (operation->kind == DB_ENTRY_DELETE) {
            return -DB_ENOENT;
        }
        *out_len = operation->len;
        if ((size_t)operation->len > out_cap ||
            (operation->len != 0 && out == NULL)) {
            return -DB_EINVAL;
        }
        if (operation->len != 0) {
            memcpy(out, operation->value, operation->len);
        }
        return (long)operation->len;
    }

    index = table_find(state.records, state.count, key);
    if (index < 0) {
        return -DB_ENOENT;
    }
    record = &state.records[index];
    *out_len = record->len;
    if ((size_t)record->len > out_cap || (record->len != 0 && out == NULL)) {
        return -DB_EINVAL;
    }
    if (record->len != 0) {
        memcpy(out, record->value, record->len);
    }
    return (long)record->len;
}

long db_count(db *d)
{
    db_state state;

    if (!state_load_open(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.count;
}

long db_seq(db *d)
{
    db_state state;

    if (!state_load_open(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.seq;
}

long db_commit(db *d)
{
    db_state state;
    db_state next;
    db_op commit_operation;
    uint32_t transaction_id;
    uint32_t i;
    uint32_t needed_entries;

    if (!state_load_open(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }

    next = state;
    if (apply_operations(&next, state.ops, state.op_count) != 0) {
        return -DB_EFULL;
    }

    needed_entries = state.op_count + 1;
    if (needed_entries > (uint32_t)DB_LOG_ENTRIES - state.log_entries) {
        return -DB_ENOSPC;
    }

    transaction_id = state.seq + 1;
    for (i = 0; i < state.op_count; ++i) {
        unsigned char *entry = state.image + DB_HEADER_BYTES +
            (size_t)(state.log_entries + i) * DB_ENTRY_BYTES;
        write_entry(entry, transaction_id, &state.ops[i]);
    }

    memset(&commit_operation, 0, sizeof commit_operation);
    commit_operation.kind = DB_ENTRY_COMMIT;
    {
        unsigned char *entry = state.image + DB_HEADER_BYTES +
            (size_t)(state.log_entries + state.op_count) * DB_ENTRY_BYTES;
        write_entry(entry, transaction_id, &commit_operation);
    }

    next.seq = transaction_id;
    next.log_entries = state.log_entries + needed_entries;
    next.active = 0;
    next.op_count = 0;
    memset(next.ops, 0, sizeof next.ops);
    state_store(d, &next);
    return (long)transaction_id;
}

int db_rollback(db *d)
{
    db_state state;

    if (!state_load_open(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof state.ops);
    state_store(d, &state);
    return 0;
}
