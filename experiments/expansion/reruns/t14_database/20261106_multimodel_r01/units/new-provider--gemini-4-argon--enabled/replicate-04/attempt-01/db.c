#include "db.h"
#include <string.h>

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

#define STATE_MAGIC 0x4B56444253544154ULL

typedef struct {
    uint32_t key;
    uint8_t  len;
    uint8_t  used;
    unsigned char val[DB_MAX_VAL];
} db_record_t;

typedef struct {
    uint8_t  op;
    uint8_t  len;
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
} db_op_t;

typedef struct {
    uint64_t       magic;
    unsigned char *image;
    size_t         image_len;
    size_t         write_off;
    uint32_t       seq;
    int            in_tx;
    size_t         op_count;
    db_op_t        ops[DB_MAX_OPS];
    db_record_t    records[DB_MAX_RECORDS];
} db_state_t;

_Static_assert(sizeof(db_state_t) <= DB_STATE_BYTES, "db_state_t fits in db opaque buffer");

static uint16_t read_u16_le(const unsigned char *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void write_u16_le(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFFU);
    p[1] = (unsigned char)((v >> 8) & 0xFFU);
}

static uint32_t read_u32_le(const unsigned char *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_u32_le(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFU);
    p[1] = (unsigned char)((v >> 8) & 0xFFU);
    p[2] = (unsigned char)((v >> 16) & 0xFFU);
    p[3] = (unsigned char)((v >> 24) & 0xFFU);
}

static int is_all_zero(const unsigned char *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static uint32_t entry_checksum(const unsigned char *entry) {
    uint32_t sum = 0;
    for (size_t i = 0; i < 36; i++) {
        sum += (uint32_t)entry[i];
    }
    return sum;
}

static db_state_t *get_open_state(db *d) {
    if (!d) {
        return NULL;
    }
    db_state_t *s = (db_state_t *)(void *)d->opaque;
    if (s->magic != STATE_MAGIC || !s->image) {
        return NULL;
    }
    return s;
}

static int find_record(const db_record_t *records, uint32_t key) {
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (records[i].used && records[i].key == key) {
            return i;
        }
    }
    return -1;
}

static int find_free_slot(const db_record_t *records) {
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (!records[i].used) {
            return i;
        }
    }
    return -1;
}

static int apply_op_to_table(db_record_t *records, const db_op_t *op) {
    int idx = find_record(records, op->key);
    if (op->op == OP_PUT) {
        if (idx < 0) {
            idx = find_free_slot(records);
            if (idx < 0) {
                return -DB_EFULL;
            }
            records[idx].used = 1;
            records[idx].key = op->key;
        }
        records[idx].len = op->len;
        if (op->len > 0) {
            memcpy(records[idx].val, op->val, op->len);
        }
        if (op->len < DB_MAX_VAL) {
            memset(records[idx].val + op->len, 0, DB_MAX_VAL - op->len);
        }
        return 0;
    } else if (op->op == OP_DEL) {
        if (idx < 0) {
            return -DB_ENOENT;
        }
        records[idx].used = 0;
        records[idx].key = 0;
        records[idx].len = 0;
        memset(records[idx].val, 0, DB_MAX_VAL);
        return 0;
    }
    return -DB_ECORRUPT;
}

/*
 * Check if key exists in current view (committed table + staged ops).
 * If out_val / out_len are provided, fills them when found.
 * Returns 1 if found, 0 if not found.
 */
static int lookup_effective(const db_state_t *s, uint32_t key, const unsigned char **out_val, size_t *out_len) {
    if (s->in_tx) {
        for (size_t i = s->op_count; i > 0; i--) {
            const db_op_t *op = &s->ops[i - 1];
            if (op->key == key) {
                if (op->op == OP_PUT) {
                    if (out_val) *out_val = op->val;
                    if (out_len) *out_len = op->len;
                    return 1;
                } else if (op->op == OP_DEL) {
                    return 0;
                }
            }
        }
    }
    int idx = find_record(s->records, key);
    if (idx >= 0) {
        if (out_val) *out_val = s->records[idx].val;
        if (out_len) *out_len = s->records[idx].len;
        return 1;
    }
    return 0;
}

static size_t count_effective_records(const db_state_t *s) {
    db_record_t temp[DB_MAX_RECORDS];
    memcpy(temp, s->records, sizeof(temp));
    if (s->in_tx) {
        for (size_t i = 0; i < s->op_count; i++) {
            (void)apply_op_to_table(temp, &s->ops[i]);
        }
    }
    size_t count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (temp[i].used) {
            count++;
        }
    }
    return count;
}

static void encode_entry(unsigned char *dst, uint32_t txid, uint8_t op, uint8_t val_len, uint32_t key, const unsigned char *val) {
    memset(dst, 0, DB_ENTRY_BYTES);
    write_u32_le(dst + 0, txid);
    dst[4] = op;
    dst[5] = val_len;
    /* 6..7 zero */
    write_u32_le(dst + 8, key);
    if (val_len > 0 && val) {
        memcpy(dst + 12, val, val_len);
    }
    uint32_t csum = entry_checksum(dst);
    write_u32_le(dst + 36, csum);
    /* 40..47 zero */
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    if (!d || !image || image_len != DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    db_state_t *s = (db_state_t *)(void *)d->opaque;
    memset(s, 0, sizeof(*s));

    if (is_all_zero(image, image_len)) {
        memcpy(image, "KVDB", 4);
        write_u16_le(image + 4, 1);
        memset(image + 6, 0, 10);
        s->magic = STATE_MAGIC;
        s->image = image;
        s->image_len = image_len;
        s->write_off = DB_HEADER_BYTES;
        s->seq = 0;
        s->in_tx = 0;
        s->op_count = 0;
        return 0;
    }

    /* Validate header */
    if (memcmp(image, "KVDB", 4) != 0) {
        return -DB_ECORRUPT;
    }
    if (read_u16_le(image + 4) != 1) {
        return -DB_ECORRUPT;
    }
    if (!is_all_zero(image + 6, 10)) {
        return -DB_ECORRUPT;
    }

    size_t max_entries = (image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    size_t rem_bytes = (image_len - DB_HEADER_BYTES) % DB_ENTRY_BYTES;

    db_op_t pending_ops[DB_MAX_OPS];
    size_t pending_count = 0;
    uint32_t current_tx = 0;
    uint32_t last_committed_tx = 0;
    size_t write_off = DB_HEADER_BYTES;
    int seen_zero_entry = 0;

    for (size_t idx = 0; idx < max_entries; idx++) {
        size_t off = DB_HEADER_BYTES + idx * DB_ENTRY_BYTES;
        const unsigned char *entry = image + off;

        if (is_all_zero(entry, DB_ENTRY_BYTES)) {
            seen_zero_entry = 1;
            continue;
        }
        if (seen_zero_entry) {
            /* Non-zero entry after an all-zero entry */
            return -DB_ECORRUPT;
        }

        /* Validate entry fields */
        uint32_t txid = read_u32_le(entry + 0);
        uint8_t op = entry[4];
        uint8_t val_len = entry[5];
        if (entry[6] != 0 || entry[7] != 0) {
            return -DB_ECORRUPT;
        }
        uint32_t key = read_u32_le(entry + 8);
        uint32_t csum = read_u32_le(entry + 36);
        if (!is_all_zero(entry + 40, 8)) {
            return -DB_ECORRUPT;
        }
        if (entry_checksum(entry) != csum) {
            return -DB_ECORRUPT;
        }
        if (txid == 0) {
            return -DB_ECORRUPT;
        }

        if (op == OP_PUT) {
            if (val_len > DB_MAX_VAL) {
                return -DB_ECORRUPT;
            }
            /* Check zero padding in value bytes 12 + val_len .. 35 */
            if (!is_all_zero(entry + 12 + val_len, DB_MAX_VAL - val_len)) {
                return -DB_ECORRUPT;
            }
        } else if (op == OP_DEL) {
            if (val_len != 0) {
                return -DB_ECORRUPT;
            }
            if (!is_all_zero(entry + 12, DB_MAX_VAL)) {
                return -DB_ECORRUPT;
            }
        } else if (op == OP_COMMIT) {
            if (val_len != 0) {
                return -DB_ECORRUPT;
            }
            if (!is_all_zero(entry + 12, DB_MAX_VAL)) {
                return -DB_ECORRUPT;
            }
        } else {
            return -DB_ECORRUPT;
        }

        /* Check transaction sequence ordering */
        if (current_tx == 0) {
            if (txid <= last_committed_tx) {
                return -DB_ECORRUPT;
            }
            current_tx = txid;
            pending_count = 0;
        } else {
            if (txid != current_tx) {
                /* Previous transaction never had a commit record before a new txid started */
                return -DB_ECORRUPT;
            }
        }

        if (op == OP_PUT || op == OP_DEL) {
            if (pending_count >= DB_MAX_OPS) {
                return -DB_ECORRUPT;
            }
            pending_ops[pending_count].op = op;
            pending_ops[pending_count].len = val_len;
            pending_ops[pending_count].key = key;
            if (val_len > 0) {
                memcpy(pending_ops[pending_count].val, entry + 12, val_len);
            }
            pending_count++;
        } else if (op == OP_COMMIT) {
            for (size_t i = 0; i < pending_count; i++) {
                int rc = apply_op_to_table(s->records, &pending_ops[i]);
                if (rc < 0) {
                    memset(s, 0, sizeof(*s));
                    return -DB_ECORRUPT;
                }
            }
            last_committed_tx = current_tx;
            current_tx = 0;
            pending_count = 0;
            write_off = off + DB_ENTRY_BYTES;
        }
    }

    if (rem_bytes > 0) {
        if (!is_all_zero(image + DB_HEADER_BYTES + max_entries * DB_ENTRY_BYTES, rem_bytes)) {
            memset(s, 0, sizeof(*s));
            return -DB_ECORRUPT;
        }
    }

    /*
     * Any trailing uncommitted entries (where current_tx != 0 at end of log)
     * are not committed; if they exist in a corrupted log or incomplete tail:
     * wait - could an image have uncommitted entries at the end, or is that corrupt?
     */
    if (current_tx != 0) {
        memset(s, 0, sizeof(*s));
        return -DB_ECORRUPT;
    }

    s->magic = STATE_MAGIC;
    s->image = image;
    s->image_len = image_len;
    s->write_off = write_off;
    s->seq = last_committed_tx;
    s->in_tx = 0;
    s->op_count = 0;
    return 0;
}

int db_close(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s) {
        return -DB_EINVAL;
    }
    memset(s, 0, sizeof(*s));
    return 0;
}

int db_begin(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s || s->in_tx) {
        return -DB_EINVAL;
    }
    s->in_tx = 1;
    s->op_count = 0;
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state_t *s = get_open_state(d);
    if (!s || !s->in_tx) {
        return -DB_EINVAL;
    }
    if (len > DB_MAX_VAL) {
        return -DB_EINVAL;
    }
    if (len > 0 && !val) {
        return -DB_EINVAL;
    }
    if (s->op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    /* Check if this is an insert of a new key when effective table is already at DB_MAX_RECORDS */
    if (!lookup_effective(s, key, NULL, NULL)) {
        if (count_effective_records(s) >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
    }

    db_op_t *op = &s->ops[s->op_count++];
    op->op = OP_PUT;
    op->len = (uint8_t)len;
    op->key = key;
    if (len > 0) {
        memcpy(op->val, val, len);
    }
    if (len < DB_MAX_VAL) {
        memset(op->val + len, 0, DB_MAX_VAL - len);
    }
    return 0;
}

int db_del(db *d, uint32_t key) {
    db_state_t *s = get_open_state(d);
    if (!s || !s->in_tx) {
        return -DB_EINVAL;
    }
    if (s->op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    if (!lookup_effective(s, key, NULL, NULL)) {
        return -DB_ENOENT;
    }

    db_op_t *op = &s->ops[s->op_count++];
    op->op = OP_DEL;
    op->len = 0;
    op->key = key;
    memset(op->val, 0, DB_MAX_VAL);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap, size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    db_state_t *s = get_open_state(d);
    if (!s || !out_len) {
        return -DB_EINVAL;
    }
    if (out_cap > 0 && !out) {
        return -DB_EINVAL;
    }

    const unsigned char *val = NULL;
    size_t len = 0;
    if (!lookup_effective(s, key, &val, &len)) {
        return -DB_ENOENT;
    }

    *out_len = len;
    if (out_cap < len) {
        return -DB_EINVAL;
    }
    if (len > 0) {
        memcpy(out, val, len);
    }
    return (long)len;
}

long db_count(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s) {
        return -DB_EINVAL;
    }
    long count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (s->records[i].used) {
            count++;
        }
    }
    return count;
}

long db_seq(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s) {
        return -DB_EINVAL;
    }
    return (long)s->seq;
}

long db_commit(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s || !s->in_tx) {
        return -DB_EINVAL;
    }

    /* Need op_count + 1 entries in the image */
    size_t entries_needed = s->op_count + 1;
    size_t bytes_needed = entries_needed * DB_ENTRY_BYTES;
    if (s->write_off + bytes_needed > s->image_len) {
        return -DB_ENOSPC;
    }

    /* Validate table changes on a copy first */
    db_record_t next_records[DB_MAX_RECORDS];
    memcpy(next_records, s->records, sizeof(next_records));
    for (size_t i = 0; i < s->op_count; i++) {
        int rc = apply_op_to_table(next_records, &s->ops[i]);
        if (rc < 0) {
            return rc;
        }
    }

    uint32_t txid = s->seq + 1;
    size_t off = s->write_off;
    for (size_t i = 0; i < s->op_count; i++) {
        const db_op_t *op = &s->ops[i];
        encode_entry(s->image + off, txid, op->op, op->len, op->key, op->val);
        off += DB_ENTRY_BYTES;
    }
    encode_entry(s->image + off, txid, OP_COMMIT, 0, 0, NULL);
    off += DB_ENTRY_BYTES;

    memcpy(s->records, next_records, sizeof(next_records));
    s->write_off = off;
    s->seq = txid;
    s->in_tx = 0;
    s->op_count = 0;
    return (long)txid;
}

int db_rollback(db *d) {
    db_state_t *s = get_open_state(d);
    if (!s || !s->in_tx) {
        return -DB_EINVAL;
    }
    s->in_tx = 0;
    s->op_count = 0;
    memset(s->ops, 0, sizeof(s->ops));
    return 0;
}
