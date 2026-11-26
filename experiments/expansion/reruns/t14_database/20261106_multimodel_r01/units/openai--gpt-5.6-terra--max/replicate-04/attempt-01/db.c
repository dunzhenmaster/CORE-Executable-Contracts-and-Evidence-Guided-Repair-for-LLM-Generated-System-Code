#include "db.h"

#include <string.h>

#define DB_LOG_ENTRIES ((DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES)

#define S_MAGIC_OFF       0u
#define S_MAGIC_LEN       8u
#define S_IMAGE_OFF       (S_MAGIC_OFF + S_MAGIC_LEN)
#define S_LOG_NEXT_OFF    (S_IMAGE_OFF + sizeof(unsigned char *))
#define S_SEQ_OFF         (S_LOG_NEXT_OFF + 4u)
#define S_COUNT_OFF       (S_SEQ_OFF + 4u)
#define S_TX_ACTIVE_OFF   (S_COUNT_OFF + 4u)
#define S_TX_COUNT_OFF    (S_TX_ACTIVE_OFF + 1u)
#define S_TABLE_OFF       (S_TX_COUNT_OFF + 1u)

#define S_RECORD_BYTES    (1u + 4u + 1u + DB_MAX_VAL)
#define S_STAGED_OFF      (S_TABLE_OFF + (DB_MAX_RECORDS * S_RECORD_BYTES))
#define S_STATE_END       (S_STAGED_OFF + (DB_MAX_OPS * S_RECORD_BYTES))

_Static_assert((DB_IMAGE_BYTES - DB_HEADER_BYTES) % DB_ENTRY_BYTES == 0,
               "image must contain whole log entries");
_Static_assert(S_STATE_END <= DB_STATE_BYTES,
               "private state does not fit in db::opaque");

static const unsigned char state_magic[S_MAGIC_LEN] = {
    'K', 'V', 'S', 'T', 'A', 'T', 'E', '1'
};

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

static uint32_t state_u32(const db *d, size_t offset) {
    return load_u32(d->opaque + offset);
}

static void set_state_u32(db *d, size_t offset, uint32_t value) {
    store_u32(d->opaque + offset, value);
}

static unsigned char *state_image(const db *d) {
    unsigned char *image = NULL;

    memcpy(&image, d->opaque + S_IMAGE_OFF, sizeof image);
    return image;
}

static void reset_state(db *d) {
    memset(d->opaque, 0, DB_STATE_BYTES);
}

static void initialise_state(db *d, unsigned char *image) {
    reset_state(d);
    memcpy(d->opaque + S_MAGIC_OFF, state_magic, S_MAGIC_LEN);
    memcpy(d->opaque + S_IMAGE_OFF, &image, sizeof image);
}

static int state_is_open(const db *d) {
    unsigned char *image = NULL;
    size_t i;

    if (d == NULL) {
        return 0;
    }
    for (i = 0; i < S_MAGIC_LEN; ++i) {
        if (d->opaque[S_MAGIC_OFF + i] != state_magic[i]) {
            return 0;
        }
    }
    if (d->opaque[S_TX_ACTIVE_OFF] > 1u ||
        d->opaque[S_TX_COUNT_OFF] > DB_MAX_OPS ||
        (!d->opaque[S_TX_ACTIVE_OFF] && d->opaque[S_TX_COUNT_OFF] != 0u) ||
        state_u32(d, S_LOG_NEXT_OFF) > DB_LOG_ENTRIES ||
        state_u32(d, S_COUNT_OFF) > DB_MAX_RECORDS) {
        return 0;
    }
    memcpy(&image, d->opaque + S_IMAGE_OFF, sizeof image);
    return image != NULL;
}

static unsigned char *table_record(db *d, size_t index) {
    return d->opaque + S_TABLE_OFF + (index * S_RECORD_BYTES);
}

static const unsigned char *table_record_const(const db *d, size_t index) {
    return d->opaque + S_TABLE_OFF + (index * S_RECORD_BYTES);
}

static unsigned char *staged_record(db *d, size_t index) {
    return d->opaque + S_STAGED_OFF + (index * S_RECORD_BYTES);
}

static const unsigned char *staged_record_const(const db *d, size_t index) {
    return d->opaque + S_STAGED_OFF + (index * S_RECORD_BYTES);
}

static int table_find(const db *d, uint32_t key) {
    size_t i;

    for (i = 0; i < DB_MAX_RECORDS; ++i) {
        const unsigned char *record = table_record_const(d, i);

        if (record[0] != 0u && load_u32(record + 1u) == key) {
            return (int)i;
        }
    }
    return -1;
}

static int table_free_slot(const db *d) {
    size_t i;

    for (i = 0; i < DB_MAX_RECORDS; ++i) {
        if (table_record_const(d, i)[0] == 0u) {
            return (int)i;
        }
    }
    return -1;
}

static int table_put(db *d, uint32_t key, const unsigned char *value, size_t length) {
    int index = table_find(d, key);
    unsigned char *record;

    if (index < 0) {
        index = table_free_slot(d);
        if (index < 0) {
            return -DB_EFULL;
        }
        set_state_u32(d, S_COUNT_OFF, state_u32(d, S_COUNT_OFF) + 1u);
    }

    record = table_record(d, (size_t)index);
    memset(record, 0, S_RECORD_BYTES);
    record[0] = 1u;
    store_u32(record + 1u, key);
    record[5] = (unsigned char)length;
    if (length != 0u) {
        memcpy(record + 6u, value, length);
    }
    return 0;
}

static int table_delete(db *d, uint32_t key) {
    int index = table_find(d, key);

    if (index < 0) {
        return 0;
    }
    memset(table_record(d, (size_t)index), 0, S_RECORD_BYTES);
    set_state_u32(d, S_COUNT_OFF, state_u32(d, S_COUNT_OFF) - 1u);
    return 1;
}

static int staged_latest(const db *d, uint32_t key, size_t count) {
    while (count != 0u) {
        const unsigned char *record;

        --count;
        record = staged_record_const(d, count);
        if (load_u32(record + 1u) == key) {
            return (int)count;
        }
    }
    return -1;
}

static int visible_before(const db *d, uint32_t key, size_t staged_count) {
    int index = staged_latest(d, key, staged_count);

    if (index >= 0) {
        return staged_record_const(d, (size_t)index)[0] == 1u;
    }
    return table_find(d, key) >= 0;
}

static int visible_value(const db *d, uint32_t key,
                         const unsigned char **value, size_t *length) {
    int index;

    if (d->opaque[S_TX_ACTIVE_OFF] != 0u) {
        index = staged_latest(d, key, d->opaque[S_TX_COUNT_OFF]);
        if (index >= 0) {
            const unsigned char *record = staged_record_const(d, (size_t)index);

            if (record[0] == 2u) {
                return 0;
            }
            *value = record + 6u;
            *length = record[5];
            return 1;
        }
    }

    index = table_find(d, key);
    if (index < 0) {
        return 0;
    }
    *value = table_record_const(d, (size_t)index) + 6u;
    *length = table_record_const(d, (size_t)index)[5];
    return 1;
}

static size_t visible_count_in_transaction(const db *d) {
    size_t i;
    size_t count = state_u32(d, S_COUNT_OFF);
    size_t staged_count = d->opaque[S_TX_COUNT_OFF];

    for (i = 0; i < staged_count; ++i) {
        const unsigned char *record = staged_record_const(d, i);
        int existed = visible_before(d, load_u32(record + 1u), i);

        if (record[0] == 1u) {
            if (!existed) {
                ++count;
            }
        } else if (record[0] == 2u && existed) {
            --count;
        }
    }
    return count;
}

static int staged_transaction_is_applicable(const db *d) {
    size_t i;
    size_t count = state_u32(d, S_COUNT_OFF);
    size_t staged_count = d->opaque[S_TX_COUNT_OFF];

    for (i = 0; i < staged_count; ++i) {
        const unsigned char *record = staged_record_const(d, i);
        int existed = visible_before(d, load_u32(record + 1u), i);

        if (record[0] == 1u) {
            if (!existed) {
                if (count >= DB_MAX_RECORDS) {
                    return 0;
                }
                ++count;
            }
        } else if (record[0] == 2u) {
            if (existed) {
                --count;
            }
        } else {
            return 0;
        }
    }
    return 1;
}

static void append_staged(db *d, unsigned char op, uint32_t key,
                          const unsigned char *value, size_t length) {
    size_t index = d->opaque[S_TX_COUNT_OFF];
    unsigned char *record = staged_record(d, index);

    memset(record, 0, S_RECORD_BYTES);
    record[0] = op;
    store_u32(record + 1u, key);
    record[5] = (unsigned char)length;
    if (length != 0u) {
        memcpy(record + 6u, value, length);
    }
    d->opaque[S_TX_COUNT_OFF] = (unsigned char)(index + 1u);
}

static void clear_transaction(db *d) {
    d->opaque[S_TX_ACTIVE_OFF] = 0u;
    d->opaque[S_TX_COUNT_OFF] = 0u;
    memset(d->opaque + S_STAGED_OFF, 0, DB_MAX_OPS * S_RECORD_BYTES);
}

static int image_is_zero(const unsigned char *image) {
    size_t i;

    for (i = 0; i < DB_IMAGE_BYTES; ++i) {
        if (image[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static int header_is_valid(const unsigned char *image) {
    size_t i;

    if (image[0] != 'K' || image[1] != 'V' ||
        image[2] != 'D' || image[3] != 'B' ||
        image[4] != 1u || image[5] != 0u) {
        return 0;
    }
    for (i = 6u; i < DB_HEADER_BYTES; ++i) {
        if (image[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static void initialise_header(unsigned char *image) {
    memset(image, 0, DB_HEADER_BYTES);
    image[0] = 'K';
    image[1] = 'V';
    image[2] = 'D';
    image[3] = 'B';
    image[4] = 1u;
}

static int entry_is_zero(const unsigned char *entry) {
    size_t i;

    for (i = 0; i < DB_ENTRY_BYTES; ++i) {
        if (entry[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static uint32_t entry_checksum(const unsigned char *entry) {
    uint32_t sum = 0u;
    size_t i;

    for (i = 0; i < 36u; ++i) {
        sum += entry[i];
    }
    return sum;
}

static int entry_is_valid(const unsigned char *entry) {
    unsigned char op = entry[4];
    unsigned char length = entry[5];
    size_t i;

    if (load_u32(entry) == 0u ||
        (op != 1u && op != 2u && op != 3u) ||
        entry[6] != 0u || entry[7] != 0u ||
        load_u32(entry + 36u) != entry_checksum(entry)) {
        return 0;
    }
    if ((op == 1u && length > DB_MAX_VAL) ||
        (op != 1u && length != 0u)) {
        return 0;
    }
    for (i = 12u + length; i < 36u; ++i) {
        if (entry[i] != 0u) {
            return 0;
        }
    }
    for (i = 40u; i < DB_ENTRY_BYTES; ++i) {
        if (entry[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

static void write_entry(unsigned char *entry, uint32_t transaction_id,
                        unsigned char op, uint32_t key,
                        const unsigned char *value, size_t length) {
    memset(entry, 0, DB_ENTRY_BYTES);
    store_u32(entry, transaction_id);
    entry[4] = op;
    entry[5] = (unsigned char)length;
    store_u32(entry + 8u, key);
    if (length != 0u) {
        memcpy(entry + 12u, value, length);
    }
    store_u32(entry + 36u, entry_checksum(entry));
}

static void copy_entry_operation(unsigned char *record,
                                 const unsigned char *entry) {
    size_t length = entry[5];

    memset(record, 0, S_RECORD_BYTES);
    record[0] = entry[4];
    store_u32(record + 1u, load_u32(entry + 8u));
    record[5] = (unsigned char)length;
    if (length != 0u) {
        memcpy(record + 6u, entry + 12u, length);
    }
}

static int apply_operations(db *d,
                            const unsigned char operations[DB_MAX_OPS][S_RECORD_BYTES],
                            size_t count) {
    size_t i;

    for (i = 0; i < count; ++i) {
        const unsigned char *record = operations[i];
        uint32_t key = load_u32(record + 1u);

        if (record[0] == 1u) {
            if (table_put(d, key, record + 6u, record[5]) != 0) {
                return -1;
            }
        } else if (record[0] == 2u) {
            (void)table_delete(d, key);
        } else {
            return -1;
        }
    }
    return 0;
}

static int rebuild_from_log(db *d, unsigned char *image) {
    unsigned char pending_ops[DB_MAX_OPS][S_RECORD_BYTES];
    size_t used = DB_LOG_ENTRIES;
    size_t pending_count = 0u;
    size_t pending_start = 0u;
    size_t i;
    int has_pending = 0;
    int pending_bad = 0;
    uint32_t pending_id = 0u;

    memset(pending_ops, 0, sizeof pending_ops);
    for (i = 0; i < DB_LOG_ENTRIES; ++i) {
        const unsigned char *entry = image + DB_HEADER_BYTES + (i * DB_ENTRY_BYTES);
        uint32_t transaction_id;
        unsigned char op;
        int valid;

        if (entry_is_zero(entry)) {
            size_t rest;

            used = i;
            for (rest = i + 1u; rest < DB_LOG_ENTRIES; ++rest) {
                if (!entry_is_zero(image + DB_HEADER_BYTES +
                                   (rest * DB_ENTRY_BYTES))) {
                    return -1;
                }
            }
            break;
        }

        used = i + 1u;
        transaction_id = load_u32(entry);
        op = entry[4];
        valid = entry_is_valid(entry);

        if (!has_pending) {
            has_pending = 1;
            pending_bad = 0;
            pending_count = 0u;
            pending_start = i;
            pending_id = transaction_id;
        } else if (transaction_id != pending_id) {
            pending_bad = 1;
        }
        if (!valid) {
            pending_bad = 1;
        }

        if (op == 3u) {
            if (pending_bad || !valid || transaction_id != pending_id ||
                transaction_id <= state_u32(d, S_SEQ_OFF) ||
                apply_operations(d, pending_ops, pending_count) != 0) {
                return -1;
            }
            set_state_u32(d, S_SEQ_OFF, transaction_id);
            has_pending = 0;
            pending_bad = 0;
            pending_count = 0u;
        } else if (valid) {
            if (pending_count >= DB_MAX_OPS) {
                pending_bad = 1;
            } else {
                copy_entry_operation(pending_ops[pending_count], entry);
                ++pending_count;
            }
        }
    }

    if (has_pending) {
        memset(image + DB_HEADER_BYTES + (pending_start * DB_ENTRY_BYTES),
               0,
               (DB_LOG_ENTRIES - pending_start) * DB_ENTRY_BYTES);
        set_state_u32(d, S_LOG_NEXT_OFF, (uint32_t)pending_start);
    } else {
        set_state_u32(d, S_LOG_NEXT_OFF, (uint32_t)used);
    }
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    int fresh;

    if (d == NULL || image == NULL || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    fresh = image_is_zero(image);
    if (!fresh && !header_is_valid(image)) {
        reset_state(d);
        return -DB_ECORRUPT;
    }
    if (fresh) {
        initialise_header(image);
    }

    initialise_state(d, image);
    if (rebuild_from_log(d, image) != 0) {
        reset_state(d);
        return -DB_ECORRUPT;
    }
    return 0;
}

int db_close(db *d) {
    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    reset_state(d);
    return 0;
}

int db_begin(db *d) {
    if (!state_is_open(d) || d->opaque[S_TX_ACTIVE_OFF] != 0u) {
        return -DB_EINVAL;
    }

    d->opaque[S_TX_ACTIVE_OFF] = 1u;
    d->opaque[S_TX_COUNT_OFF] = 0u;
    memset(d->opaque + S_STAGED_OFF, 0, DB_MAX_OPS * S_RECORD_BYTES);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *value, size_t length) {
    size_t staged_count;

    if (!state_is_open(d) || d->opaque[S_TX_ACTIVE_OFF] == 0u) {
        return -DB_EINVAL;
    }
    if (length > DB_MAX_VAL || (length != 0u && value == NULL)) {
        return -DB_EINVAL;
    }

    staged_count = d->opaque[S_TX_COUNT_OFF];
    if (staged_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    if (!visible_before(d, key, staged_count) &&
        visible_count_in_transaction(d) >= DB_MAX_RECORDS) {
        return -DB_EFULL;
    }

    append_staged(d, 1u, key, value, length);
    return 0;
}

int db_del(db *d, uint32_t key) {
    size_t staged_count;

    if (!state_is_open(d) || d->opaque[S_TX_ACTIVE_OFF] == 0u) {
        return -DB_EINVAL;
    }

    staged_count = d->opaque[S_TX_COUNT_OFF];
    if (!visible_before(d, key, staged_count)) {
        return -DB_ENOENT;
    }
    if (staged_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    append_staged(d, 2u, key, NULL, 0u);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap,
            size_t *out_len) {
    const unsigned char *value = NULL;
    size_t length = 0u;

    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_len == NULL || !state_is_open(d)) {
        return -DB_EINVAL;
    }
    if (!visible_value(d, key, &value, &length)) {
        return -DB_ENOENT;
    }

    *out_len = length;
    if (length > out_cap || (length != 0u && out == NULL)) {
        return -DB_EINVAL;
    }
    if (length != 0u) {
        memmove(out, value, length);
    }
    return (long)length;
}

long db_count(db *d) {
    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    return (long)state_u32(d, S_COUNT_OFF);
}

long db_seq(db *d) {
    if (!state_is_open(d)) {
        return -DB_EINVAL;
    }
    return (long)state_u32(d, S_SEQ_OFF);
}

long db_commit(db *d) {
    unsigned char *image;
    uint32_t next_log;
    uint32_t transaction_id;
    size_t staged_count;
    size_t i;

    if (!state_is_open(d) || d->opaque[S_TX_ACTIVE_OFF] == 0u) {
        return -DB_EINVAL;
    }

    staged_count = d->opaque[S_TX_COUNT_OFF];
    next_log = state_u32(d, S_LOG_NEXT_OFF);
    if (next_log > DB_LOG_ENTRIES - (staged_count + 1u)) {
        return -DB_ENOSPC;
    }
    if (!staged_transaction_is_applicable(d)) {
        return -DB_EFULL;
    }

    transaction_id = state_u32(d, S_SEQ_OFF);
    if (transaction_id == UINT32_MAX) {
        return -DB_ENOSPC;
    }
    ++transaction_id;
    image = state_image(d);

    for (i = 0; i < staged_count; ++i) {
        const unsigned char *record = staged_record_const(d, i);

        write_entry(image + DB_HEADER_BYTES +
                    ((next_log + i) * DB_ENTRY_BYTES),
                    transaction_id,
                    record[0],
                    load_u32(record + 1u),
                    record + 6u,
                    record[5]);
    }
    write_entry(image + DB_HEADER_BYTES +
                ((next_log + staged_count) * DB_ENTRY_BYTES),
                transaction_id, 3u, 0u, NULL, 0u);

    for (i = 0; i < staged_count; ++i) {
        const unsigned char *record = staged_record_const(d, i);

        if (record[0] == 1u) {
            if (table_put(d, load_u32(record + 1u), record + 6u,
                          record[5]) != 0) {
                return -DB_ECORRUPT;
            }
        } else {
            (void)table_delete(d, load_u32(record + 1u));
        }
    }

    set_state_u32(d, S_LOG_NEXT_OFF, next_log + (uint32_t)staged_count + 1u);
    set_state_u32(d, S_SEQ_OFF, transaction_id);
    clear_transaction(d);
    return (long)transaction_id;
}

int db_rollback(db *d) {
    if (!state_is_open(d) || d->opaque[S_TX_ACTIVE_OFF] == 0u) {
        return -DB_EINVAL;
    }
    clear_transaction(d);
    return 0;
}
