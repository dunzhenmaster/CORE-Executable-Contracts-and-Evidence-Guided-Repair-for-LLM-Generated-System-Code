#include "db.h"

#include <string.h>

/* The public byte array has no guaranteed alignment for a struct or pointer. */
typedef struct {
    uint32_t key;
    unsigned char value[DB_MAX_VAL];
    unsigned char len;
    unsigned char kind;
} db_item;

typedef struct {
    unsigned char tag[8];
    unsigned char *image;
    size_t log_entries;
    size_t record_count;
    size_t op_count;
    uint32_t sequence;
    unsigned char active;
    db_item records[DB_MAX_RECORDS];
    db_item ops[DB_MAX_OPS];
} db_state;

enum {
    LOG_SLOTS = (DB_IMAGE_BYTES - DB_HEADER_BYTES) / DB_ENTRY_BYTES,
    OP_PUT = 1,
    OP_DELETE = 2,
    OP_COMMIT = 3
};

static const unsigned char state_tag[8] = {'K', 'V', 'S', 'T', 'A', 'T', 'E', 1};

_Static_assert(sizeof(db_state) <= DB_STATE_BYTES, "database state is too large");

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
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_u32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static uint32_t entry_checksum(const unsigned char *p)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < 36; ++i)
        sum += p[i];
    return sum;
}

static int entry_valid(const unsigned char *p)
{
    unsigned int kind = p[4];
    unsigned int len = p[5];
    if (read_u32(p) == 0 || kind < OP_PUT || kind > OP_COMMIT)
        return 0;
    if (len > DB_MAX_VAL || (kind != OP_PUT && len != 0))
        return 0;
    if (!bytes_zero(p + 6, 2) || !bytes_zero(p + 12 + len, DB_MAX_VAL - len) ||
        !bytes_zero(p + 40, 8))
        return 0;
    return read_u32(p + 36) == entry_checksum(p);
}

static void encode_entry(unsigned char *p, uint32_t id, const db_item *item)
{
    memset(p, 0, DB_ENTRY_BYTES);
    write_u32(p, id);
    if (item != NULL) {
        p[4] = item->kind;
        p[5] = item->len;
        write_u32(p + 8, item->key);
        if (item->len != 0)
            memcpy(p + 12, item->value, item->len);
    } else {
        p[4] = OP_COMMIT;
    }
    write_u32(p + 36, entry_checksum(p));
}

static int load_state(const db *d, db_state *s)
{
    if (d == NULL || memcmp(d->opaque, state_tag, sizeof state_tag) != 0)
        return -DB_EINVAL;
    memcpy(s, d->opaque, sizeof *s);
    if (s->image == NULL || s->log_entries > LOG_SLOTS ||
        s->record_count > DB_MAX_RECORDS || s->op_count > DB_MAX_OPS ||
        s->active > 1 || (!s->active && s->op_count != 0))
        return -DB_EINVAL;
    return 0;
}

static void save_state(db *d, const db_state *s)
{
    memcpy(d->opaque, s, sizeof *s);
}

static size_t find_record(const db_item *records, size_t count, uint32_t key)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        if (records[i].key == key)
            break;
    }
    return i;
}

/* A deletion of an absent key is an idempotent operation. */
static int apply_item(db_item *records, size_t *count, const db_item *item)
{
    size_t i = find_record(records, *count, item->key);
    if (item->kind == OP_DELETE) {
        if (i != *count) {
            --*count;
            if (i != *count)
                records[i] = records[*count];
            memset(&records[*count], 0, sizeof records[*count]);
        }
        return 0;
    }
    if (i == *count) {
        if (*count == DB_MAX_RECORDS)
            return -DB_EFULL;
        ++*count;
    }
    records[i] = *item;
    return 0;
}

static int project_records(const db_state *s, db_item *records, size_t *count)
{
    size_t i;
    memcpy(records, s->records, sizeof s->records);
    *count = s->record_count;
    for (i = 0; i < s->op_count; ++i) {
        int rc = apply_item(records, count, &s->ops[i]);
        if (rc != 0)
            return rc;
    }
    return 0;
}

int db_open(db *d, unsigned char *image, size_t image_len)
{
    db_state s;
    size_t i, end = 0;
    uint32_t pending_id = 0;

    if (d == NULL)
        return -DB_EINVAL;
    memset(d->opaque, 0, sizeof d->opaque);
    if (image == NULL || image_len != DB_IMAGE_BYTES)
        return -DB_EINVAL;

    if (bytes_zero(image, DB_IMAGE_BYTES)) {
        memcpy(image, "KVDB", 4);
        image[4] = 1;
    } else if (memcmp(image, "KVDB", 4) != 0 || image[4] != 1 || image[5] != 0 ||
               !bytes_zero(image + 6, 10)) {
        return -DB_ECORRUPT;
    }

    memset(&s, 0, sizeof s);
    memcpy(s.tag, state_tag, sizeof state_tag);
    s.image = image;

    /* Find the committed prefix before validating it. This catches damaged
       operations (including zeroed entries) before a later commit marker,
       but does not mistake an unfinished tail for a committed transaction. */
    for (i = 0; i < LOG_SLOTS; ++i) {
        const unsigned char *p = image + DB_HEADER_BYTES + i * DB_ENTRY_BYTES;
        if (p[4] == OP_COMMIT)
            end = i + 1;
    }

    for (i = 0; i < end; ++i) {
        const unsigned char *p = image + DB_HEADER_BYTES + i * DB_ENTRY_BYTES;
        uint32_t id;
        if (!entry_valid(p))
            return -DB_ECORRUPT;
        id = read_u32(p);
        if (pending_id == 0) {
            if (id <= s.sequence)
                return -DB_ECORRUPT;
            pending_id = id;
        } else if (id != pending_id) {
            return -DB_ECORRUPT;
        }

        if (p[4] == OP_COMMIT) {
            size_t j;
            for (j = 0; j < s.op_count; ++j) {
                if (apply_item(s.records, &s.record_count, &s.ops[j]) != 0)
                    return -DB_ECORRUPT;
            }
            s.sequence = id;
            s.op_count = 0;
            pending_id = 0;
        } else {
            db_item *item;
            if (s.op_count == DB_MAX_OPS)
                return -DB_ECORRUPT;
            item = &s.ops[s.op_count++];
            memset(item, 0, sizeof *item);
            item->kind = p[4];
            item->len = p[5];
            item->key = read_u32(p + 8);
            if (item->len != 0)
                memcpy(item->value, p + 12, item->len);
        }
    }

    s.log_entries = end;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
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
    db_state s;
    if (load_state(d, &s) != 0 || s.active)
        return -DB_EINVAL;
    s.active = 1;
    s.op_count = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return 0;
}

int db_put(db *d, uint32_t key, const unsigned char *val, size_t len)
{
    db_state s;
    db_item item, projected[DB_MAX_RECORDS];
    size_t count;
    int rc;

    if (load_state(d, &s) != 0 || !s.active || len > DB_MAX_VAL ||
        (len != 0 && val == NULL))
        return -DB_EINVAL;
    if (s.op_count == DB_MAX_OPS)
        return -DB_EFULL;
    memset(&item, 0, sizeof item);
    item.key = key;
    item.kind = OP_PUT;
    item.len = (unsigned char)len;
    if (len != 0)
        memcpy(item.value, val, len);

    rc = project_records(&s, projected, &count);
    if (rc == 0)
        rc = apply_item(projected, &count, &item);
    if (rc != 0)
        return rc;
    s.ops[s.op_count++] = item;
    save_state(d, &s);
    return 0;
}

int db_del(db *d, uint32_t key)
{
    db_state s;
    db_item *item;
    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    if (s.op_count == DB_MAX_OPS)
        return -DB_EFULL;
    item = &s.ops[s.op_count++];
    memset(item, 0, sizeof *item);
    item->key = key;
    item->kind = OP_DELETE;
    save_state(d, &s);
    return 0;
}

long db_get(db *d, uint32_t key, unsigned char *out, size_t out_cap, size_t *out_len)
{
    db_state s;
    const db_item *item = NULL;
    size_t i;

    if (out_len == NULL)
        return -DB_EINVAL;
    *out_len = 0;
    if (load_state(d, &s) != 0 || (out == NULL && out_cap != 0))
        return -DB_EINVAL;
    if (s.active) {
        for (i = s.op_count; i != 0; --i) {
            if (s.ops[i - 1].key == key) {
                if (s.ops[i - 1].kind == OP_DELETE)
                    return -DB_ENOENT;
                item = &s.ops[i - 1];
                break;
            }
        }
    }
    if (item == NULL) {
        i = find_record(s.records, s.record_count, key);
        if (i == s.record_count)
            return -DB_ENOENT;
        item = &s.records[i];
    }
    *out_len = item->len;
    if (out_cap < item->len || (item->len != 0 && out == NULL))
        return -DB_EINVAL;
    if (item->len != 0)
        memcpy(out, item->value, item->len);
    return (long)item->len;
}

long db_count(db *d)
{
    db_state s;
    if (load_state(d, &s) != 0)
        return -DB_EINVAL;
    return (long)s.record_count;
}

long db_seq(db *d)
{
    db_state s;
    if (load_state(d, &s) != 0)
        return -DB_EINVAL;
    return (long)s.sequence;
}

long db_commit(db *d)
{
    db_state s;
    db_item projected[DB_MAX_RECORDS];
    unsigned char encoded[(DB_MAX_OPS + 1) * DB_ENTRY_BYTES];
    size_t count, needed, offset, i;
    uint32_t next;
    int rc;

    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    rc = project_records(&s, projected, &count);
    if (rc != 0)
        return rc;
    needed = s.op_count + 1;
    if (needed > LOG_SLOTS - s.log_entries || s.sequence == UINT32_MAX)
        return -DB_ENOSPC;
    next = s.sequence + UINT32_C(1);

    /* Finish all fallible checks before modifying either persistent or live
       state. Publish the commit marker only after all its operations. */
    for (i = 0; i < s.op_count; ++i)
        encode_entry(encoded + i * DB_ENTRY_BYTES, next, &s.ops[i]);
    encode_entry(encoded + s.op_count * DB_ENTRY_BYTES, next, NULL);
    offset = DB_HEADER_BYTES + s.log_entries * DB_ENTRY_BYTES;
    /* Reclaim an abandoned tail, including bytes beyond this new transaction. */
    memset(s.image + offset, 0, DB_IMAGE_BYTES - offset);
    if (s.op_count != 0)
        memcpy(s.image + offset, encoded, s.op_count * DB_ENTRY_BYTES);
    memcpy(s.image + offset + s.op_count * DB_ENTRY_BYTES,
           encoded + s.op_count * DB_ENTRY_BYTES, DB_ENTRY_BYTES);

    memcpy(s.records, projected, sizeof s.records);
    s.record_count = count;
    s.sequence = next;
    s.log_entries += needed;
    s.active = 0;
    s.op_count = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return (long)next;
}

int db_rollback(db *d)
{
    db_state s;
    if (load_state(d, &s) != 0 || !s.active)
        return -DB_EINVAL;
    s.active = 0;
    s.op_count = 0;
    memset(s.ops, 0, sizeof s.ops);
    save_state(d, &s);
    return 0;
}
