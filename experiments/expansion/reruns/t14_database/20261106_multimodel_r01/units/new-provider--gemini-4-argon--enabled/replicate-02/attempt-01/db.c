#include "db.h"
#include <string.h>

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

#define STATE_MAGIC 0x4B564442U /* "KVDB" */

typedef struct {
    uint8_t used;
    uint8_t len;
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
} db_record_t;

typedef struct {
    uint8_t op;
    uint8_t len;
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
} db_op_t;

typedef struct {
    uint32_t magic;
    int is_open;
    int in_tx;
    unsigned char *image;
    size_t image_len;
    size_t write_offset;
    uint32_t seq;
    size_t op_count;
    db_record_t records[DB_MAX_RECORDS];
    db_op_t ops[DB_MAX_OPS];
} db_state_t;

_Static_assert(sizeof(db_state_t) <= DB_STATE_BYTES, "db_state_t exceeds DB_STATE_BYTES");

static uint32_t read_u32_le(const unsigned char *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void write_u32_le(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFFU);
    p[1] = (unsigned char)((v >> 8) & 0xFFU);
    p[2] = (unsigned char)((v >> 16) & 0xFFU);
    p[3] = (unsigned char)((v >> 24) & 0xFFU);
}

static uint16_t read_u16_le(const unsigned char *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static void write_u16_le(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFFU);
    p[1] = (unsigned char)((v >> 8) & 0xFFU);
}

static int is_all_zero(const unsigned char *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static uint32_t calc_checksum(const unsigned char *entry) {
    uint32_t sum = 0;
    for (size_t i = 0; i < 36; i++) {
        sum += entry[i];
    }
    return sum;
}

static db_state_t *get_open_state(db *d) {
    if (!d) {
        return NULL;
    }
    db_state_t *st = (db_state_t *)d->opaque;
    if (st->magic != STATE_MAGIC || !st->is_open || !st->image) {
        return NULL;
    }
    return st;
}

static int apply_op_to_table(db_record_t *records, uint8_t op, uint32_t key, const unsigned char *val, uint8_t len) {
    if (op == OP_PUT) {
        int free_idx = -1;
        for (int i = 0; i < DB_MAX_RECORDS; i++) {
            if (records[i].used) {
                if (records[i].key == key) {
                    records[i].len = len;
                    memset(records[i].val, 0, DB_MAX_VAL);
                    if (len > 0) {
                        memcpy(records[i].val, val, len);
                    }
                    return 0;
                }
            } else if (free_idx == -1) {
                free_idx = i;
            }
        }
        if (free_idx == -1) {
            return -DB_EFULL;
        }
        records[free_idx].used = 1;
        records[free_idx].key = key;
        records[free_idx].len = len;
        memset(records[free_idx].val, 0, DB_MAX_VAL);
        if (len > 0) {
            memcpy(records[free_idx].val, val, len);
        }
        return 0;
    } else if (op == OP_DEL) {
        for (int i = 0; i < DB_MAX_RECORDS; i++) {
            if (records[i].used && records[i].key == key) {
                records[i].used = 0;
                records[i].len = 0;
                records[i].key = 0;
                memset(records[i].val, 0, DB_MAX_VAL);
                return 0;
            }
        }
        return -DB_ENOENT;
    }
    return -DB_EINVAL;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    if (!d || !image || image_len != DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    db_state_t *st = (db_state_t *)d->opaque;
    memset(st, 0, sizeof(db_state_t));

    if (is_all_zero(image, image_len)) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        write_u16_le(image + 4, 1);
        memset(image + 6, 0, 10);

        st->magic = STATE_MAGIC;
        st->is_open = 1;
        st->in_tx = 0;
        st->image = image;
        st->image_len = image_len;
        st->write_offset = DB_HEADER_BYTES;
        st->seq = 0;
        st->op_count = 0;
        return 0;
    }

    /* Validate header */
    if (image[0] != 'K' || image[1] != 'V' || image[2] != 'D' || image[3] != 'B') {
        return -DB_ECORRUPT;
    }
    if (read_u16_le(image + 4) != 1) {
        return -DB_ECORRUPT;
    }
    if (!is_all_zero(image + 6, 10)) {
        return -DB_ECORRUPT;
    }

    /* Parse log entries */
    size_t offset = DB_HEADER_BYTES;
    size_t pending_count = 0;
    uint32_t current_tx = 0;
    db_op_t pending_ops[DB_MAX_OPS];
    memset(pending_ops, 0, sizeof(pending_ops));

    while (offset + DB_ENTRY_BYTES <= image_len) {
        const unsigned char *entry = image + offset;
        if (is_all_zero(entry, DB_ENTRY_BYTES)) {
            /* Ensure all remaining bytes in image are also zero */
            if (!is_all_zero(image + offset, image_len - offset)) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
            break;
        }

        uint32_t tx_id = read_u32_le(entry + 0);
        uint8_t op = entry[4];
        uint8_t vlen = entry[5];
        uint32_t key = read_u32_le(entry + 8);
        uint32_t cksum = read_u32_le(entry + 36);

        if (tx_id < 1) {
            memset(st, 0, sizeof(db_state_t));
            return -DB_ECORRUPT;
        }
        if (entry[6] != 0 || entry[7] != 0) {
            memset(st, 0, sizeof(db_state_t));
            return -DB_ECORRUPT;
        }
        if (!is_all_zero(entry + 40, 8)) {
            memset(st, 0, sizeof(db_state_t));
            return -DB_ECORRUPT;
        }
        if (calc_checksum(entry) != cksum) {
            memset(st, 0, sizeof(db_state_t));
            return -DB_ECORRUPT;
        }

        if (op == OP_PUT) {
            if (vlen > DB_MAX_VAL) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
            if (!is_all_zero(entry + 12 + vlen, DB_MAX_VAL - vlen)) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
        } else if (op == OP_DEL) {
            if (vlen != 0 || !is_all_zero(entry + 12, DB_MAX_VAL)) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
        } else if (op == OP_COMMIT) {
            if (vlen != 0 || key != 0 || !is_all_zero(entry + 12, DB_MAX_VAL)) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
        } else {
            memset(st, 0, sizeof(db_state_t));
            return -DB_ECORRUPT;
        }

        if (current_tx == 0) {
            if (tx_id <= st->seq) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
            current_tx = tx_id;
            pending_count = 0;
        } else {
            if (tx_id != current_tx) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
        }

        if (op == OP_PUT || op == OP_DEL) {
            if (pending_count >= DB_MAX_OPS) {
                memset(st, 0, sizeof(db_state_t));
                return -DB_ECORRUPT;
            }
            pending_ops[pending_count].op = op;
            pending_ops[pending_count].len = vlen;
            pending_ops[pending_count].key = key;
            memcpy(pending_ops[pending_count].val, entry + 12, DB_MAX_VAL);
            pending_count++;
        } else if (op == OP_COMMIT) {
            for (size_t i = 0; i < pending_count; i++) {
                int rc = apply_op_to_table(st->records, pending_ops[i].op,
                                           pending_ops[i].key, pending_ops[i].val,
                                           pending_ops[i].len);
                if (rc != 0) {
                    memset(st, 0, sizeof(db_state_t));
                    return -DB_ECORRUPT;
                }
            }
            st->seq = current_tx;
            current_tx = 0;
            pending_count = 0;
        }

        offset += DB_ENTRY_BYTES;
    }

    /* Check any trailing bytes after the last full 48-byte slot */
    if (!is_all_zero(image + offset, image_len - offset)) {
        memset(st, 0, sizeof(db_state_t));
        return -DB_ECORRUPT;
    }

    /* Unterminated transaction is invalid committed log record */
    if (current_tx != 0) {
        memset(st, 0, sizeof(db_state_t));
        return -DB_ECORRUPT;
    }

    st->magic = STATE_MAGIC;
    st->is_open = 1;
    st->in_tx = 0;
    st->image = image;
    st->image_len = image_len;
    st->write_offset = offset;
    st->op_count = 0;
    return 0;
}

int db_close(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    memset(st, 0, sizeof(db_state_t));
    return 0;
}

int db_begin(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx = 1;
    st->op_count = 0;
    memset(st->ops, 0, sizeof(st->ops));
    return 0;
}

static int key_exists_in_view(const db_state_t *st, uint32_t key) {
    for (size_t i = st->op_count; i > 0; i--) {
        const db_op_t *op = &st->ops[i - 1];
        if (op->key == key) {
            return (op->op == OP_PUT) ? 1 : 0;
        }
    }
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (st->records[i].used && st->records[i].key == key) {
            return 1;
        }
    }
    return 0;
}

static size_t count_in_view(const db_state_t *st) {
    db_record_t temp[DB_MAX_RECORDS];
    memcpy(temp, st->records, sizeof(temp));
    for (size_t i = 0; i < st->op_count; i++) {
        (void)apply_op_to_table(temp, st->ops[i].op, st->ops[i].key, st->ops[i].val, st->ops[i].len);
    }
    size_t count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (temp[i].used) {
            count++;
        }
    }
    return count;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    if (len > DB_MAX_VAL) {
        return -DB_EINVAL;
    }
    if (len > 0 && !val) {
        return -DB_EINVAL;
    }
    if (st->op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    if (!key_exists_in_view(st, key) && count_in_view(st) >= DB_MAX_RECORDS) {
        return -DB_EFULL;
    }

    db_op_t *op = &st->ops[st->op_count++];
    op->op = OP_PUT;
    op->len = (uint8_t)len;
    op->key = key;
    memset(op->val, 0, DB_MAX_VAL);
    if (len > 0) {
        memcpy(op->val, val, len);
    }
    return 0;
}

int db_del(db *d, uint32_t key) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    if (st->op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }
    if (!key_exists_in_view(st, key)) {
        return -DB_ENOENT;
    }

    db_op_t *op = &st->ops[st->op_count++];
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

    db_state_t *st = get_open_state(d);
    if (!st || !out_len) {
        return -DB_EINVAL;
    }
    if (!out && out_cap > 0) {
        return -DB_EINVAL;
    }

    const unsigned char *found_val = NULL;
    size_t found_len = 0;
    int found = 0;

    if (st->in_tx) {
        for (size_t i = st->op_count; i > 0; i--) {
            const db_op_t *op = &st->ops[i - 1];
            if (op->key == key) {
                if (op->op == OP_DEL) {
                    return -DB_ENOENT;
                }
                found_val = op->val;
                found_len = op->len;
                found = 1;
                break;
            }
        }
    }

    if (!found) {
        for (int i = 0; i < DB_MAX_RECORDS; i++) {
            if (st->records[i].used && st->records[i].key == key) {
                found_val = st->records[i].val;
                found_len = st->records[i].len;
                found = 1;
                break;
            }
        }
    }

    if (!found) {
        return -DB_ENOENT;
    }

    *out_len = found_len;
    if (out_cap < found_len) {
        return -DB_EINVAL;
    }
    if (found_len > 0 && !out) {
        return -DB_EINVAL;
    }
    if (found_len > 0) {
        memcpy(out, found_val, found_len);
    }
    return (long)found_len;
}

long db_count(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    long count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (st->records[i].used) {
            count++;
        }
    }
    return count;
}

long db_seq(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    return (long)st->seq;
}

static void write_log_entry(unsigned char *dst, uint32_t tx_id, uint8_t op, uint8_t len, uint32_t key, const unsigned char *val) {
    memset(dst, 0, DB_ENTRY_BYTES);
    write_u32_le(dst + 0, tx_id);
    dst[4] = op;
    dst[5] = len;
    write_u32_le(dst + 8, key);
    if (len > 0 && val) {
        memcpy(dst + 12, val, len);
    }
    uint32_t cksum = calc_checksum(dst);
    write_u32_le(dst + 36, cksum);
}

long db_commit(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    if (st->seq == UINT32_MAX) {
        return -DB_ENOSPC;
    }

    size_t entries_needed = st->op_count + 1;
    size_t bytes_needed = entries_needed * DB_ENTRY_BYTES;
    if (st->write_offset > st->image_len || st->image_len - st->write_offset < bytes_needed) {
        return -DB_ENOSPC;
    }

    /* Validate table application on a temporary copy first */
    db_record_t temp[DB_MAX_RECORDS];
    memcpy(temp, st->records, sizeof(temp));
    for (size_t i = 0; i < st->op_count; i++) {
        int rc = apply_op_to_table(temp, st->ops[i].op, st->ops[i].key, st->ops[i].val, st->ops[i].len);
        if (rc != 0) {
            return rc;
        }
    }

    uint32_t next_seq = st->seq + 1;
    size_t offset = st->write_offset;

    for (size_t i = 0; i < st->op_count; i++) {
        write_log_entry(st->image + offset, next_seq, st->ops[i].op, st->ops[i].len, st->ops[i].key, st->ops[i].val);
        offset += DB_ENTRY_BYTES;
    }
    write_log_entry(st->image + offset, next_seq, OP_COMMIT, 0, 0, NULL);
    offset += DB_ENTRY_BYTES;

    memcpy(st->records, temp, sizeof(temp));
    st->write_offset = offset;
    st->seq = next_seq;
    st->in_tx = 0;
    st->op_count = 0;
    memset(st->ops, 0, sizeof(st->ops));

    return (long)next_seq;
}

int db_rollback(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx = 0;
    st->op_count = 0;
    memset(st->ops, 0, sizeof(st->ops));
    return 0;
}
