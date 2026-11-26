#include "db.h"

#include <string.h>

#define DB_STATE_MAGIC UINT32_C(0x4b564453)

enum {
    DB_OP_PUT = 1,
    DB_OP_DEL = 2,
    DB_OP_COMMIT = 3,
    DB_LOG_CAPACITY = (DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES
};

typedef struct db_record {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_record;

typedef struct db_operation {
    uint32_t key;
    unsigned char kind;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_operation;

typedef struct db_state {
    uint32_t magic;
    unsigned char *image;
    size_t image_len;
    uint32_t seq;
    uint32_t log_entries;
    uint32_t count;
    uint32_t op_count;
    unsigned char active;
    db_record records[DB_MAX_RECORDS];
    db_operation ops[DB_MAX_OPS];
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "private state exceeds db storage");

static void clear_database_state(db *d)
{
    memset(d->opaque, 0, sizeof(d->opaque));
}

static void load_state(const db *d, db_state *state)
{
    memcpy(state, d->opaque, sizeof(*state));
}

static void save_state(db *d, const db_state *state)
{
    clear_database_state(d);
    memcpy(d->opaque, state, sizeof(*state));
}

static int operation_is_valid(const db_operation *op)
{
    if (op->kind == DB_OP_PUT) {
        return op->len <= DB_MAX_VAL;
    }
    return op->kind == DB_OP_DEL && op->len == 0;
}

static int state_is_open(const db_state *state)
{
    uint32_t i;

    if (state->magic != DB_STATE_MAGIC || state->image == NULL ||
        state->image_len != DB_IMAGE_BYTES || state->active > 1 ||
        state->count > DB_MAX_RECORDS || state->op_count > DB_MAX_OPS ||
        state->log_entries > DB_LOG_CAPACITY ||
        state->seq > state->log_entries) {
        return 0;
    }

    for (i = 0; i < state->count; ++i) {
        if (state->records[i].len > DB_MAX_VAL) {
            return 0;
        }
    }
    for (i = 0; i < state->op_count; ++i) {
        if (!operation_is_valid(&state->ops[i])) {
            return 0;
        }
    }
    return 1;
}

static int load_open_state(db *d, db_state *state)
{
    if (d == NULL) {
        return 0;
    }
    load_state(d, state);
    return state_is_open(state);
}

static uint32_t read_u32_le(const unsigned char *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_u32_le(unsigned char *p, uint32_t value)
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

static int image_is_all_zero(const unsigned char *image)
{
    return bytes_are_zero(image, DB_IMAGE_BYTES);
}

static int header_is_valid(const unsigned char *image)
{
    return image[0] == (unsigned char)'K' &&
           image[1] == (unsigned char)'V' &&
           image[2] == (unsigned char)'D' &&
           image[3] == (unsigned char)'B' &&
           image[4] == 1 && image[5] == 0 &&
           bytes_are_zero(image + 6, DB_HEADER_BYTES - 6);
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

static int entry_is_zero(const unsigned char *entry)
{
    return bytes_are_zero(entry, DB_ENTRY_BYTES);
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

static int entry_is_valid(const unsigned char *entry)
{
    unsigned char kind;
    unsigned char len;
    size_t i;

    if (read_u32_le(entry) == 0 || entry[6] != 0 || entry[7] != 0 ||
        !bytes_are_zero(entry + 40, 8) ||
        read_u32_le(entry + 36) != entry_checksum(entry)) {
        return 0;
    }

    kind = entry[4];
    len = entry[5];
    if (kind == DB_OP_PUT) {
        if (len > DB_MAX_VAL) {
            return 0;
        }
        for (i = (size_t)12 + len; i < 36; ++i) {
            if (entry[i] != 0) {
                return 0;
            }
        }
        return 1;
    }

    if (kind != DB_OP_DEL && kind != DB_OP_COMMIT) {
        return 0;
    }
    if (len != 0 || !bytes_are_zero(entry + 12, DB_MAX_VAL)) {
        return 0;
    }
    return 1;
}

static void write_log_entry(unsigned char *entry, uint32_t transaction_id,
                            unsigned char kind, uint32_t key,
                            const unsigned char *value, unsigned char len)
{
    memset(entry, 0, DB_ENTRY_BYTES);
    write_u32_le(entry, transaction_id);
    entry[4] = kind;
    entry[5] = len;
    write_u32_le(entry + 8, key);
    if (kind == DB_OP_PUT && len != 0) {
        memmove(entry + 12, value, len);
    }
    write_u32_le(entry + 36, entry_checksum(entry));
}

static int record_index(const db_record *records, uint32_t count, uint32_t key)
{
    uint32_t i;

    for (i = 0; i < count; ++i) {
        if (records[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static int last_operation_index(const db_operation *ops, uint32_t count,
                                uint32_t key)
{
    uint32_t i = count;

    while (i != 0) {
        --i;
        if (ops[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static void set_record(db_record *record, uint32_t key,
                       const unsigned char *value, unsigned char len)
{
    memset(record, 0, sizeof(*record));
    record->key = key;
    record->len = len;
    if (len != 0) {
        memmove(record->value, value, len);
    }
}

static void set_operation(db_operation *op, uint32_t key, unsigned char kind,
                          const unsigned char *value, unsigned char len)
{
    memset(op, 0, sizeof(*op));
    op->key = key;
    op->kind = kind;
    op->len = len;
    if (kind == DB_OP_PUT && len != 0) {
        memmove(op->value, value, len);
    }
}

/* Build the final committed table, so an atomic transaction is checked as a
 * whole rather than rejecting an otherwise valid delete-and-put combination. */
static int build_final_table(const db_record *base, uint32_t base_count,
                             const db_operation *ops, uint32_t op_count,
                             db_record *result, uint32_t *result_count)
{
    uint32_t i;
    uint32_t count = 0;

    if (base_count > DB_MAX_RECORDS || op_count > DB_MAX_OPS) {
        return -DB_EINVAL;
    }
    for (i = 0; i < op_count; ++i) {
        if (!operation_is_valid(&ops[i])) {
            return -DB_EINVAL;
        }
    }

    for (i = 0; i < base_count; ++i) {
        int last = last_operation_index(ops, op_count, base[i].key);

        if (last >= 0 && ops[last].kind == DB_OP_DEL) {
            continue;
        }
        if (count >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
        result[count] = base[i];
        if (last >= 0) {
            set_record(&result[count], base[i].key, ops[last].value,
                       ops[last].len);
        }
        ++count;
    }

    for (i = 0; i < op_count; ++i) {
        int last;

        last = last_operation_index(ops, op_count, ops[i].key);
        if (last != (int)i || ops[i].kind == DB_OP_DEL ||
            record_index(base, base_count, ops[i].key) >= 0) {
            continue;
        }
        if (count >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
        set_record(&result[count], ops[i].key, ops[i].value, ops[i].len);
        ++count;
    }

    *result_count = count;
    return 0;
}

static void discard_log_tail(unsigned char *image, uint32_t entry_count)
{
    size_t offset = (size_t)DB_HEADER_BYTES +
                    (size_t)entry_count * DB_ENTRY_BYTES;

    memset(image + offset, 0, DB_IMAGE_BYTES - offset);
}

static void copy_log_operation(db_operation *op, const unsigned char *entry)
{
    unsigned char len = entry[5];

    set_operation(op, read_u32_le(entry + 8), entry[4], entry + 12, len);
}

static int recover_log(db_state *state, unsigned char *image)
{
    size_t total_entries = 0;
    size_t pos = 0;
    uint32_t committed_entries = 0;
    uint32_t next_transaction_id = 1;

    while (total_entries < DB_LOG_CAPACITY &&
           !entry_is_zero(image + DB_HEADER_BYTES +
                          total_entries * DB_ENTRY_BYTES)) {
        ++total_entries;
    }
    while (total_entries < DB_LOG_CAPACITY) {
        if (!entry_is_zero(image + DB_HEADER_BYTES +
                           total_entries * DB_ENTRY_BYTES)) {
            return -DB_ECORRUPT;
        }
        ++total_entries;
    }

    /* The preceding scan leaves total_entries at capacity. Recompute the
     * contiguous populated prefix while retaining the no-holes validation. */
    total_entries = 0;
    while (total_entries < DB_LOG_CAPACITY &&
           !entry_is_zero(image + DB_HEADER_BYTES +
                          total_entries * DB_ENTRY_BYTES)) {
        ++total_entries;
    }

    while (pos < total_entries) {
        db_operation group[DB_MAX_OPS];
        db_record candidate[DB_MAX_RECORDS];
        uint32_t group_count = 0;
        uint32_t candidate_count = 0;
        uint32_t transaction_id = 0;
        int have_transaction_id = 0;
        int too_many_operations = 0;

        for (;;) {
            const unsigned char *entry;
            uint32_t current_id;
            int rc;

            if (pos == total_entries) {
                discard_log_tail(image, committed_entries);
                state->log_entries = committed_entries;
                return 0;
            }

            entry = image + DB_HEADER_BYTES + pos * DB_ENTRY_BYTES;
            if (!entry_is_valid(entry)) {
                /* A torn final write has no commit marker, so discard its
                 * incomplete transaction. Invalid data before that is corrupt. */
                if (pos + 1 == total_entries) {
                    discard_log_tail(image, committed_entries);
                    state->log_entries = committed_entries;
                    return 0;
                }
                return -DB_ECORRUPT;
            }

            current_id = read_u32_le(entry);
            if (!have_transaction_id) {
                transaction_id = current_id;
                have_transaction_id = 1;
            } else if (current_id != transaction_id) {
                if (entry[4] != DB_OP_COMMIT && pos + 1 == total_entries) {
                    discard_log_tail(image, committed_entries);
                    state->log_entries = committed_entries;
                    return 0;
                }
                return -DB_ECORRUPT;
            }

            if (entry[4] == DB_OP_COMMIT) {
                if (transaction_id != next_transaction_id ||
                    too_many_operations) {
                    return -DB_ECORRUPT;
                }
                rc = build_final_table(state->records, state->count, group,
                                       group_count, candidate,
                                       &candidate_count);
                if (rc != 0) {
                    return -DB_ECORRUPT;
                }
                memcpy(state->records, candidate, sizeof(candidate));
                state->count = candidate_count;
                state->seq = transaction_id;
                committed_entries = (uint32_t)(pos + 1);
                ++pos;
                if (next_transaction_id == UINT32_MAX) {
                    if (pos != total_entries) {
                        return -DB_ECORRUPT;
                    }
                } else {
                    ++next_transaction_id;
                }
                break;
            }

            if (group_count < DB_MAX_OPS) {
                copy_log_operation(&group[group_count], entry);
            } else {
                too_many_operations = 1;
            }
            ++group_count;
            ++pos;
        }
    }

    state->log_entries = committed_entries;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state state;
    int rc;

    if (d == NULL || image == NULL || image_len != DB_IMAGE_BYTES) {
        if (d != NULL) {
            clear_database_state(d);
        }
        return -DB_EINVAL;
    }

    memset(&state, 0, sizeof(state));
    if (image_is_all_zero(image)) {
        write_header(image);
    } else {
        if (!header_is_valid(image)) {
            clear_database_state(d);
            return -DB_ECORRUPT;
        }
        rc = recover_log(&state, image);
        if (rc != 0) {
            clear_database_state(d);
            return rc;
        }
    }

    state.magic = DB_STATE_MAGIC;
    state.image = image;
    state.image_len = image_len;
    save_state(d, &state);
    return 0;
}

int db_close(db *d)
{
    db_state state;

    if (!load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    clear_database_state(d);
    return 0;
}

int db_begin(db *d)
{
    db_state state;

    if (!load_open_state(d, &state) || state.active != 0) {
        return -DB_EINVAL;
    }
    state.active = 1;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    save_state(d, &state);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state state;

    if (len > DB_MAX_VAL || (len != 0 && val == NULL)) {
        return -DB_EINVAL;
    }
    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    set_operation(&state.ops[state.op_count], key, DB_OP_PUT, val,
                  (unsigned char)len);
    ++state.op_count;
    save_state(d, &state);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state state;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    set_operation(&state.ops[state.op_count], key, DB_OP_DEL, NULL, 0);
    ++state.op_count;
    save_state(d, &state);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len)
{
    db_state state;
    const unsigned char *value;
    size_t len;
    int index;

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (out_len == NULL || !load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    if (out == NULL && out_cap != 0) {
        return -DB_EINVAL;
    }

    index = -1;
    if (state.active != 0) {
        index = last_operation_index(state.ops, state.op_count, key);
        if (index >= 0) {
            if (state.ops[index].kind == DB_OP_DEL) {
                return -DB_ENOENT;
            }
            value = state.ops[index].value;
            len = state.ops[index].len;
        } else {
            index = record_index(state.records, state.count, key);
            if (index < 0) {
                return -DB_ENOENT;
            }
            value = state.records[index].value;
            len = state.records[index].len;
        }
    } else {
        index = record_index(state.records, state.count, key);
        if (index < 0) {
            return -DB_ENOENT;
        }
        value = state.records[index].value;
        len = state.records[index].len;
    }

    if (len > out_cap || (len != 0 && out == NULL)) {
        *out_len = len;
        return -DB_EINVAL;
    }
    if (len != 0) {
        memmove(out, value, len);
    }
    *out_len = len;
    return (long)len;
}

long db_count(db *d)
{
    db_state state;

    if (!load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.count;
}

long db_seq(db *d)
{
    db_state state;

    if (!load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.seq;
}

long db_commit(db *d)
{
    db_state state;
    db_record candidate[DB_MAX_RECORDS];
    uint32_t candidate_count = 0;
    uint32_t needed_entries;
    uint32_t transaction_id;
    uint32_t i;
    int rc;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }

    needed_entries = state.op_count + 1;
    if (needed_entries > DB_LOG_CAPACITY - state.log_entries ||
        state.seq == UINT32_MAX) {
        return -DB_ENOSPC;
    }

    rc = build_final_table(state.records, state.count, state.ops,
                           state.op_count, candidate, &candidate_count);
    if (rc != 0) {
        return rc;
    }

    transaction_id = state.seq + 1;
    for (i = 0; i < state.op_count; ++i) {
        unsigned char *entry = state.image + DB_HEADER_BYTES +
                               (size_t)(state.log_entries + i) * DB_ENTRY_BYTES;
        write_log_entry(entry, transaction_id, state.ops[i].kind,
                        state.ops[i].key, state.ops[i].value,
                        state.ops[i].len);
    }
    write_log_entry(state.image + DB_HEADER_BYTES +
                        (size_t)(state.log_entries + state.op_count) *
                            DB_ENTRY_BYTES,
                    transaction_id, DB_OP_COMMIT, 0, NULL, 0);

    memcpy(state.records, candidate, sizeof(candidate));
    state.count = candidate_count;
    state.seq = transaction_id;
    state.log_entries += needed_entries;
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    save_state(d, &state);
    return (long)transaction_id;
}

int db_rollback(db *d)
{
    db_state state;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    save_state(d, &state);
    return 0;
}
