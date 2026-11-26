#include "db.h"
#include <string.h>

#define DB_MAGIC_INTERNAL 0x4244564bU /* "KVDB" */

#define OP_PUT    1
#define OP_DEL    2
#define OP_COMMIT 3

typedef struct {
    uint32_t key;
    uint8_t  len;
    uint8_t  used;
    uint8_t  pad[2];
    unsigned char val[DB_MAX_VAL];
} db_record;

typedef struct {
    uint8_t  op;
    uint8_t  len;
    uint8_t  pad[2];
    uint32_t key;
    unsigned char val[DB_MAX_VAL];
} db_staged_op;

typedef struct {
    uint32_t magic;
    uint8_t  is_open;
    uint8_t  in_tx;
    uint8_t  rec_count;
    uint8_t  op_count;
    unsigned char *image;
    size_t   image_len;
    size_t   write_off;
    uint32_t seq;
    db_record records[DB_MAX_RECORDS];
    db_staged_op ops[DB_MAX_OPS];
} db_state;

typedef char db_state_size_check[(sizeof(db_state) <= DB_STATE_BYTES) ? 1 : -1];

static uint32_t read_u32_le(const unsigned char *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_u32_le(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
    p[2] = (unsigned char)((v >> 16) & 0xffU);
    p[3] = (unsigned char)((v >> 24) & 0xffU);
}

static uint16_t read_u16_le(const unsigned char *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void write_u16_le(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
}

static int is_all_zero(const unsigned char *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static uint32_t compute_checksum(const unsigned char *entry) {
    uint32_t sum = 0;
    for (size_t i = 0; i < 36; i++) {
        sum += (uint32_t)entry[i];
    }
    return sum;
}

static db_state *get_open_state(db *d) {
    if (!d) {
        return NULL;
    }
    db_state *st = (db_state *)d->opaque;
    if (st->magic != DB_MAGIC_INTERNAL || !st->is_open || !st->image) {
        return NULL;
    }
    return st;
}

static int find_record(const db_record *recs, uint32_t key) {
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (recs[i].used && recs[i].key == key) {
            return i;
        }
    }
    return -1;
}

static int apply_op_to_table(db_record *recs, uint8_t *rec_count,
                             uint8_t op, uint32_t key,
                             const unsigned char *val, uint8_t len) {
    int idx = find_record(recs, key);
    if (op == OP_PUT) {
        if (idx >= 0) {
            recs[idx].len = len;
            memset(recs[idx].val, 0, DB_MAX_VAL);
            if (len > 0) {
                memcpy(recs[idx].val, val, len);
            }
            return 0;
        }
        if (*rec_count >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
        for (int i = 0; i < DB_MAX_RECORDS; i++) {
            if (!recs[i].used) {
                recs[i].used = 1;
                recs[i].key = key;
                recs[i].len = len;
                memset(recs[i].val, 0, DB_MAX_VAL);
                if (len > 0) {
                    memcpy(recs[i].val, val, len);
                }
                (*rec_count)++;
                return 0;
            }
        }
        return -DB_EFULL;
    } else if (op == OP_DEL) {
        if (idx >= 0) {
            recs[idx].used = 0;
            recs[idx].key = 0;
            recs[idx].len = 0;
            memset(recs[idx].val, 0, DB_MAX_VAL);
            (*rec_count)--;
        }
        return 0;
    }
    return -DB_ECORRUPT;
}

static void write_entry(unsigned char *dst, uint32_t txid, uint8_t op,
                        uint8_t len, uint32_t key, const unsigned char *val) {
    memset(dst, 0, DB_ENTRY_BYTES);
    write_u32_le(dst + 0, txid);
    dst[4] = op;
    dst[5] = len;
    /* 6..7 zero */
    write_u32_le(dst + 8, key);
    if (len > 0 && val != NULL) {
        memcpy(dst + 12, val, len);
    }
    uint32_t csum = compute_checksum(dst);
    write_u32_le(dst + 36, csum);
    /* 40..47 zero */
}

int db_open(db *d, unsigned char *image, size_t image_len) {
    if (!d) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, DB_STATE_BYTES);
    if (!image || image_len < DB_IMAGE_BYTES) {
        return -DB_EINVAL;
    }

    db_state *st = (db_state *)d->opaque;

    if (is_all_zero(image, image_len)) {
        image[0] = 'K';
        image[1] = 'V';
        image[2] = 'D';
        image[3] = 'B';
        write_u16_le(image + 4, 1);
        memset(image + 6, 0, 10);

        st->magic = DB_MAGIC_INTERNAL;
        st->is_open = 1;
        st->in_tx = 0;
        st->rec_count = 0;
        st->op_count = 0;
        st->image = image;
        st->image_len = image_len;
        st->write_off = DB_HEADER_BYTES;
        st->seq = 0;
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

    size_t off = DB_HEADER_BYTES;
    uint32_t last_seq = 0;
    int in_log_tx = 0;
    uint32_t cur_txid = 0;
    db_staged_op pending[DB_MAX_OPS];
    uint8_t pending_count = 0;

    while (off + DB_ENTRY_BYTES <= image_len) {
        const unsigned char *ent = image + off;
        if (is_all_zero(ent, DB_ENTRY_BYTES)) {
            /* All remaining bytes in the image must also be zero */
            if (!is_all_zero(image + off, image_len - off)) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
            break;
        }

        uint32_t txid = read_u32_le(ent + 0);
        uint8_t op = ent[4];
        uint8_t vlen = ent[5];
        uint32_t key = read_u32_le(ent + 8);
        uint32_t csum = read_u32_le(ent + 36);

        if (txid == 0) {
            memset(d->opaque, 0, DB_STATE_BYTES);
            return -DB_ECORRUPT;
        }
        if (ent[6] != 0 || ent[7] != 0) {
            memset(d->opaque, 0, DB_STATE_BYTES);
            return -DB_ECORRUPT;
        }
        if (!is_all_zero(ent + 40, 8)) {
            memset(d->opaque, 0, DB_STATE_BYTES);
            return -DB_ECORRUPT;
        }
        if (compute_checksum(ent) != csum) {
            memset(d->opaque, 0, DB_STATE_BYTES);
            return -DB_ECORRUPT;
        }

        if (op == OP_PUT) {
            if (vlen > DB_MAX_VAL) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
            if (!is_all_zero(ent + 12 + vlen, DB_MAX_VAL - vlen)) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
        } else if (op == OP_DEL) {
            if (vlen != 0 || !is_all_zero(ent + 12, DB_MAX_VAL)) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
        } else if (op == OP_COMMIT) {
            if (vlen != 0 || key != 0 || !is_all_zero(ent + 12, DB_MAX_VAL)) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
        } else {
            memset(d->opaque, 0, DB_STATE_BYTES);
            return -DB_ECORRUPT;
        }

        if (!in_log_tx) {
            if (txid <= last_seq) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
            in_log_tx = 1;
            cur_txid = txid;
            pending_count = 0;
        } else {
            if (txid != cur_txid) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
        }

        if (op == OP_PUT || op == OP_DEL) {
            if (pending_count >= DB_MAX_OPS) {
                memset(d->opaque, 0, DB_STATE_BYTES);
                return -DB_ECORRUPT;
            }
            pending[pending_count].op = op;
            pending[pending_count].len = vlen;
            pending[pending_count].key = key;
            memset(pending[pending_count].val, 0, DB_MAX_VAL);
            if (vlen > 0) {
                memcpy(pending[pending_count].val, ent + 12, vlen);
            }
            pending_count++;
        } else if (op == OP_COMMIT) {
            for (uint8_t i = 0; i < pending_count; i++) {
                int rc = apply_op_to_table(st->records, &st->rec_count,
                                           pending[i].op, pending[i].key,
                                           pending[i].val, pending[i].len);
                if (rc < 0) {
                    memset(d->opaque, 0, DB_STATE_BYTES);
                    return -DB_ECORRUPT;
                }
            }
            last_seq = cur_txid;
            in_log_tx = 0;
            pending_count = 0;
        }

        off += DB_ENTRY_BYTES;
    }

    /* Check trailing bytes if image_len is not a multiple of DB_ENTRY_BYTES after header */
    if (off < image_len && !is_all_zero(image + off, image_len - off)) {
        memset(d->opaque, 0, DB_STATE_BYTES);
        return -DB_ECORRUPT;
    }

    if (in_log_tx) {
        memset(d->opaque, 0, DB_STATE_BYTES);
        return -DB_ECORRUPT;
    }

    st->magic = DB_MAGIC_INTERNAL;
    st->is_open = 1;
    st->in_tx = 0;
    st->op_count = 0;
    st->image = image;
    st->image_len = image_len;
    st->write_off = off;
    st->seq = last_seq;
    return 0;
}

int db_close(db *d) {
    db_state *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    memset(d->opaque, 0, DB_STATE_BYTES);
    return 0;
}

int db_begin(db *d) {
    db_state *st = get_open_state(d);
    if (!st || st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx = 1;
    st->op_count = 0;
    return 0;
}

static int simulated_count_with_ops(const db_state *st) {
    uint32_t keys[DB_MAX_RECORDS + DB_MAX_OPS];
    int count = 0;
    for (int i = 0; i < DB_MAX_RECORDS; i++) {
        if (st->records[i].used) {
            keys[count++] = st->records[i].key;
        }
    }
    for (int i = 0; i < st->op_count; i++) {
        uint32_t k = st->ops[i].key;
        int found = -1;
        for (int j = 0; j < count; j++) {
            if (keys[j] == k) {
                found = j;
                break;
            }
        }
        if (st->ops[i].op == OP_PUT) {
            if (found < 0) {
                keys[count++] = k;
            }
        } else if (st->ops[i].op == OP_DEL) {
            if (found >= 0) {
                keys[found] = keys[count - 1];
                count--;
            }
        }
    }
    return count;
}

static int key_exists_in_tx(const db_state *st, uint32_t key) {
    for (int i = (int)st->op_count - 1; i >= 0; i--) {
        if (st->ops[i].key == key) {
            return st->ops[i].op == OP_PUT ? 1 : 0;
        }
    }
    return find_record(st->records, key) >= 0 ? 1 : 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len) {
    db_state *st = get_open_state(d);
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
    if (!key_exists_in_tx(st, key)) {
        if (simulated_count_with_ops(st) >= DB_MAX_RECORDS) {
            return -DB_EFULL;
        }
    }

    db_staged_op *op = &st->ops[st->op_count++];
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
    db_state *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    if (st->op_count >= DB_MAX_OPS) {
        return -DB_EFULL;
    }

    db_staged_op *op = &st->ops[st->op_count++];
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
    db_state *st = get_open_state(d);
    if (!st || !out_len) {
        return -DB_EINVAL;
    }
    if (out_cap > 0 && !out) {
        return -DB_EINVAL;
    }

    const unsigned char *found_val = NULL;
    size_t found_len = 0;
    int resolved = 0;

    if (st->in_tx) {
        for (int i = (int)st->op_count - 1; i >= 0; i--) {
            if (st->ops[i].key == key) {
                if (st->ops[i].op == OP_DEL) {
                    return -DB_ENOENT;
                }
                found_val = st->ops[i].val;
                found_len = st->ops[i].len;
                resolved = 1;
                break;
            }
        }
    }

    if (!resolved) {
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
    if (found_len > 0) {
        if (!out) {
            return -DB_EINVAL;
        }
        memcpy(out, found_val, found_len);
    }
    return (long)found_len;
}

long db_count(db *d) {
    db_state *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    return (long)st->rec_count;
}

long db_seq(db *d) {
    db_state *st = get_open_state(d);
    if (!st) {
        return -DB_EINVAL;
    }
    return (long)st->seq;
}

long db_commit(db *d) {
    db_state *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }

    size_t entries_needed = (size_t)st->op_count + 1;
    size_t bytes_needed = entries_needed * DB_ENTRY_BYTES;
    if (st->write_off + bytes_needed > st->image_len) {
        return -DB_ENOSPC;
    }

    /* Validate table capacity on a copy first */
    db_record tmp_recs[DB_MAX_RECORDS];
    memcpy(tmp_recs, st->records, sizeof(tmp_recs));
    uint8_t tmp_count = st->rec_count;
    for (uint8_t i = 0; i < st->op_count; i++) {
        int rc = apply_op_to_table(tmp_recs, &tmp_count,
                                   st->ops[i].op, st->ops[i].key,
                                   st->ops[i].val, st->ops[i].len);
        if (rc < 0) {
            return rc;
        }
    }

    uint32_t next_seq = st->seq + 1;
    size_t off = st->write_off;
    for (uint8_t i = 0; i < st->op_count; i++) {
        write_entry(st->image + off, next_seq, st->ops[i].op,
                    st->ops[i].len, st->ops[i].key, st->ops[i].val);
        off += DB_ENTRY_BYTES;
    }
    write_entry(st->image + off, next_seq, OP_COMMIT, 0, 0, NULL);
    off += DB_ENTRY_BYTES;

    memcpy(st->records, tmp_recs, sizeof(tmp_recs));
    st->rec_count = tmp_count;
    st->write_off = off;
    st->seq = next_seq;
    st->in_tx = 0;
    st->op_count = 0;
    return (long)next_seq;
}

int db_rollback(db *d) {
    db_state *st = get_open_state(d);
    if (!st || !st->in_tx) {
        return -DB_EINVAL;
    }
    st->in_tx = 0;
    st->op_count = 0;
    return 0;
}
