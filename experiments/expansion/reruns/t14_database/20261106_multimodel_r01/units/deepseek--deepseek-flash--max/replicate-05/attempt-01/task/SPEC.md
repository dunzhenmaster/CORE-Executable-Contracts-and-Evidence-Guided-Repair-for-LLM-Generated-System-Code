# SPEC — tiny transactional key/value store

Implement `db.h` in a single C file. Do not change the header, the public
signatures, or the image layout described there. No allocation, threads, signals,
or host I/O.

## Model

A database holds at most `DB_MAX_RECORDS` records. A record maps a `uint32_t`
key to a byte string of at most `DB_MAX_VAL` bytes; zero-length values are
allowed. The caller owns a `DB_IMAGE_BYTES`-byte image and passes it to
`db_open`; the image is the durable state.

A transaction is a staged list of at most `DB_MAX_OPS` put/delete operations:

- `db_begin` starts one transaction. Only one may be active at a time.
- `db_put` and `db_del` append to the staged list; they do not touch the image.
- `db_get` returns the value visible to the caller: the transaction's own staged
  writes take precedence over the committed table.
- `db_commit` makes the transaction durable in the image and applies it to the
  table. It returns the transaction's sequence number.
- `db_rollback` discards the staged list and leaves the image unchanged.
- `db_close` also discards an active transaction.

`db_open` on an all-zero image creates a new database. On an existing image it
rebuilds the table from the log. The header and entry layout are specified in
`db.h`.

## Errors

Functions return `0` or the value described in `db.h` on success, and a negative
`-DB_E*` code on failure:

- `DB_EINVAL` — invalid argument, no active transaction, or a closed database.
- `DB_ENOENT` — no record for the key.
- `DB_EFULL` — the table or the staged list is at capacity.
- `DB_ENOSPC` — the image has no room for the transaction.
- `DB_ECORRUPT` — the image header or a committed log record is invalid.

## Limits

`DB_IMAGE_BYTES` includes the 16-byte header; each log entry occupies 48 bytes.
Keys are arbitrary `uint32_t` values. Values are binary (they may contain NUL).
