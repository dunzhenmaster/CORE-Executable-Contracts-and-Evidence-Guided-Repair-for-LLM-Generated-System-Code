#include "db.h"

#include <string.h>

#define STATE_MARKER UINT32_C(0x4b564431)
#define ENTRY_CAPACITY ((DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES)

enum {
    LOG_PUT = 1,
    LOG_DELETE = 2,
    LOG_COMMIT = 3
};

typedef struct {
    uint32_t key;
    unsigned char value[DB_MAX_VAL];
    unsigned char len;
    unsigned char used;
} record;

typedef struct {
    uint32_t key;
    unsigned char value[DB_MAX_VAL];
    unsigned char len;
    unsigned char type;
} operation;

typedef struct {
    uint32_t marker;
    unsigned char *image;
    size_t image_len;
    uint32_t log_entries;
    uint32_t seq;
    uint32_t count;
    uint32_t active;
    uint32_t op_count;
    record records[DB_MAX_RECORDS];
    operation ops[DB_MAX_OPS];
} db_state;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "private state exceeds db storage");

static void put_u32_le(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static uint32_t get_u32_le(const unsigned char *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint32_t entry_checksum(const unsigned char *entry) {
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < 36; ++i) {
        sum += entry[i];
    }
    return sum;
}

static unsigned char *entry_at(unsigned char *image, size_t index) {
    return image + DB_HEADER_BYTES + index * DB_ENTRY_BYTES;
}

static const unsigned char *const_entry_at(const unsigned char *image, size_t index) {
    return image + DB_HEADER_BYTES + index * DB_ENTRY_BYTES;
}

static int bytes_are_zero(const unsigned char *p, size_t n) {
    size_t i;

    for (i = 0; i < n; ++i) {
        if (p[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int image_is_all_zero(const unsigned char *image) {
    return bytes_are_zero(image, DB_IMAGE_BYTES);
}

static int entry_is_zero(const unsigned char *entry) {
    return bytes_are_zero(entry, DB_ENTRY_BYTES);
}

static int entries_are_zero_from(const unsigned char *image, size_t index) {
    while (index < ENTRY_CAPACITY) {
        if (!entry_is_zero(const_entry_at(image, index))) {
            return 0;
        }
        ++index;
    }
    return 1;
}

static void initialize_header(unsigned char *image) {
    memset(image, 0, DB_HEADER_BYTES);
    image[0] = (unsigned char)'K';
    image[1] = (unsigned char)'V';
    image[2] = (unsigned char)'D';
    image[3] = (unsigned char)'B';
    image[4] = 1;
}

static int header_is_valid(const unsigned char *image) {
    size_t i;

    if (image[0] != (unsigned char)'K' || image[1] != (unsigned char)'V'
        || image[2] != (unsigned char)'D' || image[3] != (unsigned char)'B'
        || image[4] != 1 || image[5] != 0) {
        return 0;
    }
    for (i = 6; i < DB_HEADER_BYTES; ++i) {
        if (image[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int operation_is_valid(const operation *op) {
    if (op->type == LOG_PUT) {
        return op->len <= DB_MAX_VAL;
    }
    return op->type == LOG_DELETE && op->len == 0;
}

static int state_is_open(const db_state *state) {
    uint32_t records_seen = 0;
    uint32_t i;
    uint32_t j;

    if (state->marker != STATE_MARKER || state->image == NULL
        || state->image_len < DB_IMAGE_BYTES
        || state->log_entries > ENTRY_CAPACITY
        || state->count > DB_MAX_RECORDS
        || state->active > 1 || state->op_count > DB_MAX_OPS
        || (!state->active && state->op_count != 0)) {
        return 0;
    }

    for (i = 0; i < DB_MAX_RECORDS; ++i) {
        if (state->records[i].used > 1) {
            return 0;
        }
        if (state->records[i].used != 0) {
            if (state->records[i].len > DB_MAX_VAL) {
                return 0;
            }
            ++records_seen;
            for (j = 0; j < i; ++j) {
                if (state->records[j].used != 0
                    && state->records[j].key == state->records[i].key) {
                    return 0;
                }
            }
        }
    }
    if (records_seen != state->count) {
        return 0;
    }

    for (i = 0; i < state->op_count; ++i) {
        if (!operation_is_valid(&state->ops[i])) {
            return 0;
        }
    }
    return 1;
}

static int load_open_state(db *d, db_state *state) {
    if (d == NULL) {
        return 0;
    }
    memcpy(state, d->opaque, sizeof(*state));
    return state_is_open(state);
}

static void store_state(db *d, const db_state *state) {
    memcpy(d->opaque, state, sizeof(*state));
}

static int find_record(const record records[DB_MAX_RECORDS], uint32_t key) {
    uint32_t i;

    for (i = 0; i < DB_MAX_RECORDS; ++i) {
        if (records[i].used != 0 && records[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static int find_free_record(const record records[DB_MAX_RECORDS]) {
    uint32_t i;

    for (i = 0; i < DB_MAX_RECORDS; ++i) {
        if (records[i].used == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void clear_record(record *rec) {
    memset(rec, 0, sizeof(*rec));
}

static void set_record(record *rec, uint32_t key, const unsigned char *value, unsigned char len) {
    rec->used = 1;
    rec->key = key;
    rec->len = len;
    memset(rec->value, 0, sizeof(rec->value));
    if (len != 0) {
        memcpy(rec->value, value, len);
    }
}

static int operation_is_last_for_key(const operation *ops, uint32_t op_count, uint32_t index) {
    uint32_t i;

    for (i = index + 1; i < op_count; ++i) {
        if (ops[i].key == ops[index].key) {
            return 0;
        }
    }
    return 1;
}

/* Apply the final operation for each key, so capacity is judged on final state. */
static int apply_operations(record records[DB_MAX_RECORDS], uint32_t *count,
                            const operation *ops, uint32_t op_count) {
    record work[DB_MAX_RECORDS];
    uint32_t work_count = *count;
    uint32_t i;

    if (op_count > DB_MAX_OPS) {
        return -DB_EINVAL;
    }
    for (i = 0; i < op_count; ++i) {
        if (!operation_is_valid(&ops[i])) {
            return -DB_EINVAL;
        }
    }

    memcpy(work, records, sizeof(work));

    for (i = 0; i < op_count; ++i) {
        int index;

        if (!operation_is_last_for_key(ops, op_count, i) || ops[i].type != LOG_DELETE) {
            continue;
        }
        index = find_record(work, ops[i].key);
        if (index >= 0) {
            clear_record(&work[index]);
            --work_count;
        }
    }

    for (i = 0; i < op_count; ++i) {
        int index;

        if (!operation_is_last_for_key(ops, op_count, i) || ops[i].type != LOG_PUT) {
            continue;
        }
        index = find_record(work, ops[i].key);
        if (index < 0) {
            if (work_count >= DB_MAX_RECORDS) {
                return -DB_EFULL;
            }
            index = find_free_record(work);
            if (index < 0) {
                return -DB_EFULL;
            }
            ++work_count;
        }
        set_record(&work[index], ops[i].key, ops[i].value, ops[i].len);
    }

    memcpy(records, work, sizeof(work));
    *count = work_count;
    return 0;
}

static int entry_common_is_valid(const unsigned char *entry, uint32_t transaction_id) {
    size_t i;

    if (transaction_id == 0 || get_u32_le(entry) != transaction_id
        || get_u32_le(entry + 36) != entry_checksum(entry)
        || entry[6] != 0 || entry[7] != 0) {
        return 0;
    }
    for (i = 40; i < DB_ENTRY_BYTES; ++i) {
        if (entry[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int decode_log_operation(const unsigned char *entry, uint32_t transaction_id,
                                operation *op) {
    unsigned char len;
    size_t i;

    if (!entry_common_is_valid(entry, transaction_id)
        || (entry[4] != LOG_PUT && entry[4] != LOG_DELETE)) {
        return 0;
    }

    len = entry[5];
    if (entry[4] == LOG_PUT) {
        if (len > DB_MAX_VAL) {
            return 0;
        }
    } else if (len != 0) {
        return 0;
    }
    for (i = len; i < DB_MAX_VAL; ++i) {
        if (entry[12 + i] != 0) {
            return 0;
        }
    }

    memset(op, 0, sizeof(*op));
    op->type = entry[4];
    op->key = get_u32_le(entry + 8);
    op->len = len;
    if (len != 0) {
        memcpy(op->value, entry + 12, len);
    }
    return 1;
}

static int commit_entry_is_valid(const unsigned char *entry, uint32_t transaction_id) {
    if (!entry_common_is_valid(entry, transaction_id)
        || entry[4] != LOG_COMMIT || entry[5] != 0) {
        return 0;
    }
    return get_u32_le(entry + 8) == 0
        && bytes_are_zero(entry + 12, DB_MAX_VAL);
}

static void encode_log_operation(unsigned char *entry, uint32_t transaction_id,
                                 const operation *op) {
    memset(entry, 0, DB_ENTRY_BYTES);
    put_u32_le(entry, transaction_id);
    entry[4] = op->type;
    entry[5] = op->len;
    put_u32_le(entry + 8, op->key);
    if (op->len != 0) {
        memcpy(entry + 12, op->value, op->len);
    }
    put_u32_le(entry + 36, entry_checksum(entry));
}

static void encode_commit_entry(unsigned char *entry, uint32_t transaction_id) {
    memset(entry, 0, DB_ENTRY_BYTES);
    put_u32_le(entry, transaction_id);
    entry[4] = LOG_COMMIT;
    put_u32_le(entry + 36, entry_checksum(entry));
}

/* Rebuild committed state and discard any unterminated suffix of the log. */
static int recover_existing_image(db_state *state) {
    record rebuilt[DB_MAX_RECORDS];
    uint32_t rebuilt_count = 0;
    uint32_t sequence = 0;
    size_t position = 0;
    size_t used_entries = 0;

    memset(rebuilt, 0, sizeof(rebuilt));

    while (position < ENTRY_CAPACITY) {
        size_t start;
        size_t end;
        uint32_t transaction_id;
        uint32_t operation_count;
        operation operations[DB_MAX_OPS];
        uint32_t i;

        if (entry_is_zero(const_entry_at(state->image, position))) {
            if (!entries_are_zero_from(state->image, position)) {
                return -DB_ECORRUPT;
            }
            used_entries = position;
            break;
        }

        start = position;
        end = position;
        while (end < ENTRY_CAPACITY
               && !entry_is_zero(const_entry_at(state->image, end))
               && const_entry_at(state->image, end)[4] != LOG_COMMIT) {
            ++end;
        }

        if (end == ENTRY_CAPACITY
            || entry_is_zero(const_entry_at(state->image, end))) {
            used_entries = start;
            break;
        }

        operation_count = (uint32_t)(end - start);
        if (operation_count > DB_MAX_OPS) {
            return -DB_ECORRUPT;
        }
        transaction_id = sequence + 1;
        for (i = 0; i < operation_count; ++i) {
            if (!decode_log_operation(const_entry_at(state->image, start + i),
                                      transaction_id, &operations[i])) {
                return -DB_ECORRUPT;
            }
        }
        if (!commit_entry_is_valid(const_entry_at(state->image, end), transaction_id)) {
            return -DB_ECORRUPT;
        }
        if (apply_operations(rebuilt, &rebuilt_count, operations, operation_count) != 0) {
            return -DB_ECORRUPT;
        }

        ++sequence;
        position = end + 1;
        used_entries = position;
    }

    if (used_entries < ENTRY_CAPACITY) {
        memset(entry_at(state->image, used_entries), 0,
               (ENTRY_CAPACITY - used_entries) * DB_ENTRY_BYTES);
    }

    memcpy(state->records, rebuilt, sizeof(rebuilt));
    memset(state->ops, 0, sizeof(state->ops));
    state->log_entries = (uint32_t)used_entries;
    state->seq = sequence;
    state->count = rebuilt_count;
    state->active = 0;
    state->op_count = 0;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    db_state state;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    memset(&state, 0, sizeof(state));
    state.marker = STATE_MARKER;
    state.image = image;
    state.image_len = image_len;

    if (image_is_all_zero(image)) {
        initialize_header(image);
        store_state(d, &state);
        return 0;
    }
    if (!header_is_valid(image)) {
        return -DB_ECORRUPT;
    }
    if (recover_existing_image(&state) != 0) {
        return -DB_ECORRUPT;
    }

    store_state(d, &state);
    return 0;
}

int db_close(db *d) {
    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, sizeof(d->opaque));
    return 0;
}

int db_begin(db *d) {
    db_state state;

    if (!load_open_state(d, &state) || state.active != 0) {
        return -DB_EINVAL;
    }
    state.active = 1;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    store_state(d, &state);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state state;
    operation *op;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if (len > DB_MAX_VAL || (len != 0 && val == NULL)) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    op = &state.ops[state.op_count];
    memset(op, 0, sizeof(*op));
    op->type = LOG_PUT;
    op->key = key;
    op->len = (unsigned char)len;
    if (len != 0) {
        memcpy(op->value, val, len);
    }
    ++state.op_count;
    store_state(d, &state);
    return 0;
}

int db_del(db *d, uint32_t key) {
    db_state state;
    operation *op;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    op = &state.ops[state.op_count];
    memset(op, 0, sizeof(*op));
    op->type = LOG_DELETE;
    op->key = key;
    ++state.op_count;
    store_state(d, &state);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap, size_t *out_len) {
    db_state state;
    const unsigned char *value = NULL;
    size_t value_len = 0;
    uint32_t i;
    int index;

    if (out_len != NULL) {
        *out_len = 0;
    }
    if (out_len == NULL || !load_open_state(d, &state)) {
        return -DB_EINVAL;
    }

    if (state.active != 0) {
        i = state.op_count;
        while (i != 0) {
            --i;
            if (state.ops[i].key == key) {
                if (state.ops[i].type == LOG_DELETE) {
                    return -DB_ENOENT;
                }
                value = state.ops[i].value;
                value_len = state.ops[i].len;
                break;
            }
        }
    }

    if (value == NULL) {
        index = find_record(state.records, key);
        if (index < 0) {
            return -DB_ENOENT;
        }
        value = state.records[index].value;
        value_len = state.records[index].len;
    }

    *out_len = value_len;
    if (value_len != 0 && (out == NULL || out_cap < value_len)) {
        return -DB_EINVAL;
    }
    if (value_len != 0) {
        memcpy(out, value, value_len);
    }
    return (long)value_len;
}

long db_count(db *d) {
    db_state state;

    if (!load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.count;
}

long db_seq(db *d) {
    db_state state;

    if (!load_open_state(d, &state)) {
        return -DB_EINVAL;
    }
    return (long)state.seq;
}

long db_commit(db *d) {
    db_state state;
    record committed_records[DB_MAX_RECORDS];
    uint32_t committed_count;
    uint32_t transaction_id;
    uint32_t i;
    int apply_result;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    if ((size_t)state.op_count + 1 > ENTRY_CAPACITY - state.log_entries) {
        return -DB_ENOSPC;
    }

    memcpy(committed_records, state.records, sizeof(committed_records));
    committed_count = state.count;
    apply_result = apply_operations(committed_records, &committed_count,
                                    state.ops, state.op_count);
    if (apply_result != 0) {
        return apply_result;
    }

    transaction_id = state.seq + 1;
    for (i = 0; i < state.op_count; ++i) {
        encode_log_operation(entry_at(state.image, state.log_entries + i),
                             transaction_id, &state.ops[i]);
    }
    encode_commit_entry(entry_at(state.image, state.log_entries + state.op_count),
                        transaction_id);

    memcpy(state.records, committed_records, sizeof(committed_records));
    state.count = committed_count;
    state.seq = transaction_id;
    state.log_entries += state.op_count + 1;
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    store_state(d, &state);
    return (long)transaction_id;
}

int db_rollback(db *d) {
    db_state state;

    if (!load_open_state(d, &state) || state.active == 0) {
        return -DB_EINVAL;
    }
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof(state.ops));
    store_state(d, &state);
    return 0;
}
