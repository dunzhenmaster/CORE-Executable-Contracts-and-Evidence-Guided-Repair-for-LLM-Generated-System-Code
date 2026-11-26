#include "db.h"

#include <string.h>

#define DB_STATE_TAG UINT32_C(0x4b564453)

#define LOG_OP_PUT    1u
#define LOG_OP_DELETE 2u
#define LOG_OP_COMMIT 3u

typedef struct db_record {
    uint32_t key;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_record;

typedef struct db_staged_op {
    uint32_t key;
    unsigned char op;
    unsigned char len;
    unsigned char value[DB_MAX_VAL];
} db_staged_op;

typedef struct db_state {
    uint32_t tag;
    unsigned char active;
    unsigned char op_count;
    unsigned char reserved[2];
    unsigned char *image;
    size_t image_len;
    uint32_t seq;
    size_t log_end;
    size_t count;
    db_record records[DB_MAX_RECORDS];
    db_staged_op ops[DB_MAX_OPS];
} db_state;

typedef struct log_entry {
    uint32_t tid;
    uint32_t key;
    unsigned char op;
    unsigned char len;
    const unsigned char *value;
} log_entry;

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "private state exceeds db storage");

static uint16_t load_u16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t load_u32(const unsigned char *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static void store_u32(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static int state_is_open(const db *d) {
    uint32_t tag;

    if (d == NULL) {
        return 0;
    }
    memcpy(&tag, d->opaque, sizeof tag);
    return tag == DB_STATE_TAG;
}

static void load_state(db_state *state, const db *d) {
    memcpy(state, d->opaque, sizeof *state);
}

static void store_state(db *d, const db_state *state) {
    memset(d->opaque, 0, DB_STATE_BYTES);
    memcpy(d->opaque, state, sizeof *state);
}

static int image_is_zero(const unsigned char *image) {
    size_t i;

    for (i = 0; i < DB_IMAGE_BYTES; ++i) {
        if (image[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int bytes_are_zero(const unsigned char *p, size_t count) {
    size_t i;

    for (i = 0; i < count; ++i) {
        if (p[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int entry_is_zero(const unsigned char *entry) {
    return bytes_are_zero(entry, DB_ENTRY_BYTES);
}

static uint32_t entry_checksum(const unsigned char *entry) {
    uint32_t sum = 0;
    size_t i;

    for (i = 0; i < 36; ++i) {
        sum += (uint32_t)entry[i];
    }
    return sum;
}

static void initialize_header(unsigned char *image) {
    memset(image, 0, DB_HEADER_BYTES);
    image[0] = (unsigned char)'K';
    image[1] = (unsigned char)'V';
    image[2] = (unsigned char)'D';
    image[3] = (unsigned char)'B';
    image[4] = 1;
    image[5] = 0;
}

static int header_is_valid(const unsigned char *image) {
    size_t i;

    if (image[0] != (unsigned char)'K' || image[1] != (unsigned char)'V'
        || image[2] != (unsigned char)'D' || image[3] != (unsigned char)'B') {
        return 0;
    }
    if (load_u16(image + 4) != 1) {
        return 0;
    }
    for (i = 6; i < DB_HEADER_BYTES; ++i) {
        if (image[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int record_index(const db_record *records, size_t count, uint32_t key) {
    size_t i;

    for (i = 0; i < count; ++i) {
        if (records[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

static void set_record(db_record *record, uint32_t key,
                       const unsigned char *value, unsigned char len) {
    record->key = key;
    record->len = len;
    memset(record->value, 0, DB_MAX_VAL);
    if (len != 0) {
        memcpy(record->value, value, len);
    }
}

static int table_put(db_record *records, size_t *count, uint32_t key,
                     const unsigned char *value, unsigned char len) {
    int index = record_index(records, *count, key);

    if (index >= 0) {
        set_record(&records[index], key, value, len);
        return 0;
    }
    if (*count >= DB_MAX_RECORDS) {
        return -DB_EFULL;
    }
    set_record(&records[*count], key, value, len);
    ++*count;
    return 0;
}

static int table_delete(db_record *records, size_t *count, uint32_t key) {
    int index = record_index(records, *count, key);

    if (index < 0) {
        return -DB_ENOENT;
    }
    --*count;
    if ((size_t)index != *count) {
        records[index] = records[*count];
    }
    memset(&records[*count], 0, sizeof records[*count]);
    return 0;
}

static int apply_staged(const db_state *state, db_record *records,
                        size_t *count) {
    size_t i;
    int result;

    if (state->count > DB_MAX_RECORDS || state->op_count > DB_MAX_OPS) {
        return -DB_EINVAL;
    }
    memcpy(records, state->records, sizeof(state->records));
    *count = state->count;
    for (i = 0; i < state->op_count; ++i) {
        const db_staged_op *op = &state->ops[i];

        if (op->op == LOG_OP_PUT && op->len <= DB_MAX_VAL) {
            result = table_put(records, count, op->key, op->value, op->len);
        } else if (op->op == LOG_OP_DELETE && op->len == 0) {
            result = table_delete(records, count, op->key);
        } else {
            return -DB_EINVAL;
        }
        if (result != 0) {
            return result;
        }
    }
    return 0;
}

static int parse_entry(const unsigned char *entry, log_entry *parsed) {
    unsigned char op = entry[4];
    unsigned char len = entry[5];
    size_t i;

    if (load_u32(entry) == 0) {
        return 0;
    }
    if (op != LOG_OP_PUT && op != LOG_OP_DELETE && op != LOG_OP_COMMIT) {
        return 0;
    }
    if (entry[6] != 0 || entry[7] != 0) {
        return 0;
    }
    if (op == LOG_OP_PUT) {
        if (len > DB_MAX_VAL) {
            return 0;
        }
    } else if (len != 0) {
        return 0;
    }
    for (i = (size_t)12 + len; i < 36; ++i) {
        if (entry[i] != 0) {
            return 0;
        }
    }
    if (load_u32(entry + 36) != entry_checksum(entry)) {
        return 0;
    }
    if (!bytes_are_zero(entry + 40, 8)) {
        return 0;
    }

    parsed->tid = load_u32(entry);
    parsed->key = load_u32(entry + 8);
    parsed->op = op;
    parsed->len = len;
    parsed->value = entry + 12;
    return 1;
}

static void write_entry(unsigned char *entry, uint32_t tid, unsigned char op,
                        uint32_t key, const unsigned char *value,
                        unsigned char len) {
    memset(entry, 0, DB_ENTRY_BYTES);
    store_u32(entry, tid);
    entry[4] = op;
    entry[5] = len;
    store_u32(entry + 8, key);
    if (len != 0) {
        memcpy(entry + 12, value, len);
    }
    store_u32(entry + 36, entry_checksum(entry));
}

static int recover_state(db_state *state) {
    db_record records[DB_MAX_RECORDS];
    db_staged_op pending[DB_MAX_OPS];
    size_t count = 0;
    size_t committed_end = DB_HEADER_BYTES;
    size_t offset;
    size_t pending_count = 0;
    uint32_t seq = 0;
    uint32_t pending_tid = 0;
    int pending_active = 0;

    memset(records, 0, sizeof records);
    memset(pending, 0, sizeof pending);

    for (offset = DB_HEADER_BYTES;
         offset + DB_ENTRY_BYTES <= DB_IMAGE_BYTES;
         offset += DB_ENTRY_BYTES) {
        const unsigned char *entry = state->image + offset;
        log_entry parsed;
        size_t i;

        if (entry_is_zero(entry)) {
            break;
        }
        if (!parse_entry(entry, &parsed)) {
            return -DB_ECORRUPT;
        }
        if (!pending_active) {
            if (parsed.tid <= seq) {
                return -DB_ECORRUPT;
            }
            pending_active = 1;
            pending_tid = parsed.tid;
            pending_count = 0;
        } else if (parsed.tid != pending_tid) {
            return -DB_ECORRUPT;
        }

        if (parsed.op == LOG_OP_COMMIT) {
            for (i = 0; i < pending_count; ++i) {
                int result;

                if (pending[i].op == LOG_OP_PUT) {
                    result = table_put(records, &count, pending[i].key,
                                       pending[i].value, pending[i].len);
                } else {
                    result = table_delete(records, &count, pending[i].key);
                }
                if (result != 0) {
                    return -DB_ECORRUPT;
                }
            }
            seq = pending_tid;
            committed_end = offset + DB_ENTRY_BYTES;
            pending_active = 0;
            pending_count = 0;
        } else {
            if (pending_count >= DB_MAX_OPS) {
                return -DB_ECORRUPT;
            }
            pending[pending_count].key = parsed.key;
            pending[pending_count].op = parsed.op;
            pending[pending_count].len = parsed.len;
            memset(pending[pending_count].value, 0, DB_MAX_VAL);
            if (parsed.len != 0) {
                memcpy(pending[pending_count].value, parsed.value, parsed.len);
            }
            ++pending_count;
        }
    }

    memcpy(state->records, records, sizeof records);
    state->count = count;
    state->seq = seq;
    state->log_end = committed_end;
    state->active = 0;
    state->op_count = 0;
    memset(state->ops, 0, sizeof state->ops);
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    db_state state;
    int result;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    memset(d->opaque, 0, DB_STATE_BYTES);
    memset(&state, 0, sizeof state);
    state.tag = DB_STATE_TAG;
    state.image = image;
    state.image_len = image_len;
    state.log_end = DB_HEADER_BYTES;

    if (image_is_zero(image)) {
        initialize_header(image);
        store_state(d, &state);
        return 0;
    }
    if (!header_is_valid(image)) {
        return -DB_ECORRUPT;
    }

    result = recover_state(&state);
    if (result != 0) {
        return result;
    }
    store_state(d, &state);
    return 0;
}

int db_close(db *d) {
    if (d == NULL) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, DB_STATE_BYTES);
    return 0;
}

int db_begin(db *d) {
    db_state state;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (state.active) {
        return -DB_EINVAL;
    }
    state.active = 1;
    state.op_count = 0;
    memset(state.ops, 0, sizeof state.ops);
    store_state(d, &state);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state state;
    db_record visible[DB_MAX_RECORDS];
    size_t visible_count;
    int result;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (!state.active || len > DB_MAX_VAL || (len != 0 && val == NULL)) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    result = apply_staged(&state, visible, &visible_count);
    if (result != 0) {
        return result;
    }
    if (record_index(visible, visible_count, key) < 0
        && visible_count >= DB_MAX_RECORDS) {
        return -DB_EFULL;
    }

    state.ops[state.op_count].key = key;
    state.ops[state.op_count].op = LOG_OP_PUT;
    state.ops[state.op_count].len = (unsigned char)len;
    memset(state.ops[state.op_count].value, 0, DB_MAX_VAL);
    if (len != 0) {
        memcpy(state.ops[state.op_count].value, val, len);
    }
    ++state.op_count;
    store_state(d, &state);
    return 0;
}

int db_del(db *d, uint32_t key) {
    db_state state;
    db_record visible[DB_MAX_RECORDS];
    size_t visible_count;
    int result;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (!state.active) {
        return -DB_EINVAL;
    }
    if (state.op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    result = apply_staged(&state, visible, &visible_count);
    if (result != 0) {
        return result;
    }
    if (record_index(visible, visible_count, key) < 0) {
        return -DB_ENOENT;
    }

    state.ops[state.op_count].key = key;
    state.ops[state.op_count].op = LOG_OP_DELETE;
    state.ops[state.op_count].len = 0;
    memset(state.ops[state.op_count].value, 0, DB_MAX_VAL);
    ++state.op_count;
    store_state(d, &state);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len) {
    db_state state;
    const unsigned char *value = NULL;
    unsigned char len = 0;
    int index;
    size_t i;

    if (out_len == NULL) {
        return -DB_EINVAL;
    }
    *out_len = 0;
    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);

    if (state.active) {
        for (i = state.op_count; i != 0; --i) {
            const db_staged_op *op = &state.ops[i - 1];

            if (op->key != key) {
                continue;
            }
            if (op->op == LOG_OP_DELETE) {
                return -DB_ENOENT;
            }
            if (op->op != LOG_OP_PUT || op->len > DB_MAX_VAL) {
                return -DB_EINVAL;
            }
            value = op->value;
            len = op->len;
            break;
        }
    }
    if (value == NULL) {
        index = record_index(state.records, state.count, key);
        if (index < 0) {
            return -DB_ENOENT;
        }
        value = state.records[index].value;
        len = state.records[index].len;
    }

    *out_len = len;
    if (out_cap < len || (len != 0 && out == NULL)) {
        return -DB_EINVAL;
    }
    if (len != 0) {
        memcpy(out, value, len);
    }
    return (long)len;
}

long db_count(db *d) {
    db_state state;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (state.count > DB_MAX_RECORDS) {
        return -DB_EINVAL;
    }
    return (long)state.count;
}

long db_seq(db *d) {
    db_state state;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    return (long)state.seq;
}

long db_commit(db *d) {
    db_state state;
    db_record next_records[DB_MAX_RECORDS];
    size_t next_count;
    size_t needed;
    size_t i;
    uint32_t tid;
    int result;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (!state.active) {
        return -DB_EINVAL;
    }
    result = apply_staged(&state, next_records, &next_count);
    if (result != 0) {
        return result;
    }
    needed = (size_t)state.op_count + 1;
    if (state.log_end < DB_HEADER_BYTES || state.log_end > DB_IMAGE_BYTES
        || (state.log_end - DB_HEADER_BYTES) % DB_ENTRY_BYTES != 0
        || needed > (DB_IMAGE_BYTES - state.log_end) / DB_ENTRY_BYTES) {
        return -DB_ENOSPC;
    }
    if (state.seq == UINT32_MAX) {
        return -DB_ENOSPC;
    }

    tid = state.seq + 1;
    memset(state.image + state.log_end, 0, DB_IMAGE_BYTES - state.log_end);
    for (i = 0; i < state.op_count; ++i) {
        const db_staged_op *op = &state.ops[i];

        write_entry(state.image + state.log_end + i * DB_ENTRY_BYTES,
                    tid, op->op, op->key, op->value, op->len);
    }
    write_entry(state.image + state.log_end + state.op_count * DB_ENTRY_BYTES,
                tid, LOG_OP_COMMIT, 0, NULL, 0);

    memcpy(state.records, next_records, sizeof next_records);
    state.count = next_count;
    state.seq = tid;
    state.log_end += needed * DB_ENTRY_BYTES;
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof state.ops);
    store_state(d, &state);
    return (long)tid;
}

int db_rollback(db *d) {
    db_state state;

    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    load_state(&state, d);
    if (!state.active) {
        return -DB_EINVAL;
    }
    state.active = 0;
    state.op_count = 0;
    memset(state.ops, 0, sizeof state.ops);
    store_state(d, &state);
    return 0;
}
