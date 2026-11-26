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
    uint8_t  val[DB_MAX_VAL];
} db_record_t;

typedef struct {
    uint8_t  op;
    uint8_t  len;
    uint32_t key;
    uint8_t  val[DB_MAX_VAL];
} db_op_t;

typedef struct {
    uint64_t       magic;
    unsigned char *image;
    size_t         image_len;
    size_t         write_off;
    uint32_t       last_seq;
    int            in_tx;
    size_t         op_count;
    db_op_t        ops[DB_MAX_OPS];
    db_record_t    records[DB_MAX_RECORDS];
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
        sum += (uint32_t)entry[i];
    }
    return sum;
}

static db_state_t *get_open_state(db *d) {
    if (!d) {
        return NULL;
    }
    db_state_t *st = (db_state_t *)d->opaque;
    if (st->magic != STATE_MAGIC || !st->image) {
        return NULL;
    }
    return st;
}

static int find_record(const db_record_t *records, uint32_t key) {
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (records[i].used && records[i].key == key) {
            return i;
        }
    }
    return -1;
}

static int apply_put(db_record_t *records, uint32_t key, const uint8_t *val, uint8_t len) {
    int idx = find_record(records, key);
    if (idx < 0) {
        for (int i = 0; i < DB_MAX_RECORDS; i++) {
            if (!records[i].used) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            return -DB_EFULL;
        }
    }
    records[idx].used = 1;
    records[idx].key = key;
    records[idx].len = len;
    memset(records[idx].val, 0, DB_MAX_VAL);
    if (len > 0) {
        memcpy(records[idx].val, val, len);
    }
    return 0;
}

static void apply_del(db_record_t *records, uint32_t key) {
    int idx = find_record(records, key);
    if (idx >= 0) {
        memset(&records[idx], 0, sizeof(records[idx]));
    }
}

static int count_effective_records(const db_state_t *st, uint32_t new_key, int adding_new_key) {
    db_record_t temp[DB_MAX_RECORDS];
    memcpy(temp, st->records, sizeof(temp));
    for (size_t i = 0; i < st->op_count; i++) {
        if (st->ops[i].op == OP_PUT) {
            int rc = apply_put(temp, st->ops[i].key, st->ops[i].val, st->ops[i].len);
            if (rc < 0) {
                return rc;
            }
        } else if (st->ops[i].op == OP_DEL) {
            apply_del(temp, st->ops[i].key);
        }
    }
    if (adding_new_key) {
        uint8_t dummy = 0;
        int rc = apply_put(temp, new_key, &dummy, 0);
        if (rc < 0) {
            return rc;
        }
    }
    int count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (temp[i].used) {
            count++;
        }
    }
    return count;
}

static int validate_and_parse_entry(const unsigned char *entry,
                                    uint32_t *tx_id,
                                    uint8_t *op,
                                    uint8_t *vlen,
                                    uint32_t *key,
                                    const unsigned char **val_ptr) {
    uint32_t tid = read_u32_le(entry + 0);
    uint8_t  o   = entry[4];
    uint8_t  vl  = entry[5];

    if (tid < 1) {
        return -DB_ECORRUPT;
    }
    if (o != OP_PUT && o != OP_DEL && o != OP_COMMIT) {
        return -DB_ECORRUPT;
    }
    if (entry[6] != 0 || entry[7] != 0) {
        return -DB_ECORRUPT;
    }
    if (o == OP_PUT) {
        if (vl > DB_MAX_VAL) {
            return -DB_ECORRUPT;
        }
    } else if (o == OP_DEL) {
        if (vl != 0) {
            return -DB_ECORRUPT;
        }
    } else if (o == OP_COMMIT) {
        if (vl != 0 || read_u32_le(entry + 8) != 0) {
            return -DB_ECORRUPT;
        }
    }
    /* Value padding bytes (from vl to 23) must be zero */
    for (size_t i = vl; i < DB_MAX_VAL; i++) {
        if (entry[12 + i] != 0) {
            return -DB_ECORRUPT;
        }
    }
    /* For commit, key and value must be zero? Let's check: commit doesn't have a key,
       Wait: does SPEC require key == 0 for commit, or is key arbitrary/0?
       When we write commit, we write key = 0. What if an external image has key != 0 on commit?
       Wait: in db.h:
       0..3 transaction id (>= 1)
       4 op: 1 = put, 2 = delete, 3 = commit
       5 value length (0 for delete and commit; <= DB_MAX_VAL for put)
       6..7 zero
       8..11 key
       12..35 value bytes (zero padded)
       36..39 checksum = sum of bytes 0..35, modulo 2^32
       40..47 zero
       Notice db.h explicitly says "5: value length (0 for delete and commit; <= DB_MAX_VAL for put)",
       "6..7 zero", "12..35 value bytes (zero padded)", "40..47 zero". It does NOT say 8..11 is zero for commit,
       though writing 0 is standard. So we don't reject non-zero key on commit unless needed, and value bytes 0..23 are checked to be 0 since vl == 0! */
    uint32_t expected_csum = calc_checksum(entry);
    uint32_t stored_csum   = read_u32_le(entry + 36);
    if (expected_csum != stored_csum) {
        return -DB_ECORRUPT;
    }
    for (size_t i = 40; i < 48; i++) {
        if (entry[i] != 0) {
            return -DB_ECORRUPT;
        }
    }

    *tx_id   = tid;
    *op      = o;
    *vlen    = vl;
    *key     = read_u32_le(entry + 8);
    *val_ptr = entry + 12;
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    if (!d || !image || image_len != DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    db_state_t *st = (db_state_t *)d->opaque;
    memset(st, 0, sizeof(*st));

    if (is_all_zero(image, image_len)) {
        memcpy(image, "KVDB", 4);
        write_u16_le(image + 4, 1);
        memset(image + 6, 0, 10);
        st->magic     = STATE_MAGIC;
        st->image     = image;
        st->image_len = image_len;
        st->write_off = DB_HEADER_BYTES;
        st->last_seq  = 0;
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

    /* Scan log entries */
    size_t max_entries = (image_len - DB_HEADER_BYTES) / DB_ENTRY_BYTES;
    size_t trailing_start = DB_HEADER_BYTES + max_entries * DB_ENTRY_BYTES;
    if (!is_all_zero(image + trailing_start, image_len - trailing_start)) {
        return -DB_ECORRUPT;
    }

    db_op_t staged[DB_MAX_OPS];
    size_t  staged_count = 0;
    uint32_t current_tx = 0;
    uint32_t last_committed_tx = 0;
    size_t   committed_end_off = DB_HEADER_BYTES;

    for (size_t idx = 0; idx < max_entries; idx++) {
        size_t off = DB_HEADER_BYTES + idx * DB_ENTRY_BYTES;
        const unsigned char *entry = image + off;

        if (is_all_zero(entry, DB_ENTRY_BYTES)) {
            /* All remaining bytes in the image must be zero */
            if (!is_all_zero(image + off, image_len - off)) {
                return -DB_ECORRUPT;
            }
            /* If there was an uncommitted transaction in progress before EOF,
               wait: is an uncommitted transaction at the end of the log corrupt, or torn write?
               Let's check SPEC.md and db.h carefully! */
            if (current_tx != 0) {
                return -DB_ECORRUPT;
            }
            break;
        }

        uint32_t tid = 0, key = 0;
        uint8_t op = 0, vlen = 0;
        const unsigned char *val_ptr = NULL;
        int rc = validate_and_parse_entry(entry, &tid, &op, &vlen, &key, &val_ptr);
        if (rc < 0) {
            return rc;
        }

        if (current_tx == 0) {
            if (tid <= last_committed_tx) {
                return -DB_ECORRUPT;
            }
            current_tx = tid;
            staged_count = 0;
        } else {
            if (tid != current_tx) {
                return -DB_ECORRUPT;
            }
        }

        if (op == OP_PUT || op == OP_DEL) {
            if (staged_count >= DB_MAX_OPS) {
                return -DB_ECORRUPT;
            }
            staged[staged_count].op  = op;
            staged[staged_count].len = vlen;
            staged[staged_count].key = key;
            memset(staged[staged_count].val, 0, DB_MAX_VAL);
            if (vlen > 0) {
                memcpy(staged[staged_count].val, val_ptr, vlen);
            }
            staged_count++;
        } else if (op == OP_COMMIT) {
            for (size_t i = 0; i < staged_count; i++) {
                if (staged[i].op == OP_PUT) {
                    if (apply_put(st->records, staged[i].key, staged[i].val, staged[i].len) < 0) {
                        return -DB_ECORRUPT;
                    }
                } else if (staged[i].op == OP_DEL) {
                    apply_del(st->records, staged[i].key);
                }
            }
            last_committed_tx = current_tx;
            current_tx = 0;
            staged_count = 0;
            committed_end_off = off + DB_ENTRY_BYTES;
        }
    }

    if (current_tx != 0) {
        return -DB_ECORRUPT;
    }

    st->magic     = STATE_MAGIC;
    st->image     = image;
    st->image_len = image_len;
    st->write_off = committed_end_off;
    st->last_seq  = last_committed_tx;
    st->in_tx     = 0;
    st->op_count  = 0;
    return 0;
}

int db_close(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    memset(st, 0, sizeof(*st));
    return 0;
}

int db_begin(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx = 1;
    st->op_count = 0;
    return 0;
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
    int eff = count_effective_records(st, key, 1);
    if (eff < 0) {
        return eff;
    }

    db_op_t *op = &st->ops[st->op_count++];
    op->op  = OP_PUT;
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

    db_op_t *op = &st->ops[st->op_count++];
    op->op  = OP_DEL;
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
    if (out_cap > 0 && !out) {
        return -DB_EINVAL;
    }

    const uint8_t *found_val = NULL;
    uint8_t found_len = 0;
    int found = 0;

    if (st->in_tx) {
        for (size_t i = st->op_count; i > 0; i--) {
            const db_op_t *op = &st->ops[i - 1];
            if (op->key == key) {
                if (op->op == OP_DEL) {
                    return -DB_ENOENT;
                }
                if (op->op == OP_PUT) {
                    found = 1;
                    found_val = op->val;
                    found_len = op->len;
                    break;
                }
            }
        }
    }

    if (!found) {
        int idx = find_record(st->records, key);
        if (idx < 0) {
            return -DB_ENOENT;
        }
        found_val = st->records[idx].val;
        found_len = st->records[idx].len;
    }

    *out_len = found_len;
    if (out_cap < found_len) {
        return -DB_EINVAL;
    }
    if (found_len > 0 && out) {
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
    return (long)st->last_seq;
}

static void encode_entry(unsigned char *dst, uint32_t tx_id, uint8_t op, uint8_t len, uint32_t key, const uint8_t *val) {
    memset(dst, 0, DB_ENTRY_BYTES);
    write_u32_le(dst + 0, tx_id);
    dst[4] = op;
    dst[5] = len;
    write_u32_le(dst + 8, key);
    if (len > 0 && val) {
        memcpy(dst + 12, val, len);
    }
    uint32_t csum = calc_checksum(dst);
    write_u32_le(dst + 36, csum);
}

long db_commit(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }

    /* Check table capacity across all staged ops */
    int eff = count_effective_records(st, 0, 0);
    if (eff < 0) {
        return eff;
    }

    /* Needed entries: op_count + 1 (for commit entry) */
    size_t entries_needed = st->op_count + 1;
    size_t bytes_needed   = entries_needed * DB_ENTRY_BYTES;
    if (st->write_off + bytes_needed > st->image_len) {
        return -DB_ENOSPC;
    }

    if (st->last_seq == UINT32_MAX) {
        return -DB_EINVAL;
    }
    uint32_t tx_id = st->last_seq + 1;

    /* Write staged ops to image */
    size_t off = st->write_off;
    for (size_t i = 0; i < st->op_count; i++) {
        encode_entry(st->image + off,
                     tx_id,
                     st->ops[i].op,
                     st->ops[i].len,
                     st->ops[i].key,
                     st->ops[i].val);
        off += DB_ENTRY_BYTES;
    }
    /* Write commit entry */
    encode_entry(st->image + off, tx_id, OP_COMMIT, 0, 0, NULL);
    off += DB_ENTRY_BYTES;

    /* Apply to committed table */
    for (size_t i = 0; i < st->op_count; i++) {
        if (st->ops[i].op == OP_PUT) {
            apply_put(st->records, st->ops[i].key, st->ops[i].val, st->ops[i].len);
        } else if (st->ops[i].op == OP_DEL) {
            apply_del(st->records, st->ops[i].key);
        }
    }

    st->write_off = off;
    st->last_seq  = tx_id;
    st->in_tx     = 0;
    st->op_count  = 0;
    return (long)tx_id;
}

int db_rollback(db *d) {
    db_state_t *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx    = 0;
    st->op_count = 0;
    return 0;
}
