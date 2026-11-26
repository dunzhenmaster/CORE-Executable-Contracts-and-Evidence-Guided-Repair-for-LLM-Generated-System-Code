# P050 coding dossier — database baseline artifact

## Artifact

- Suite: `own_case_database/` (T14, single-file transactional key/value store)
- Generation: deepseek-flash, baseline arm (thin prompt: `task/SPEC.md` + `task/db.h` +
  `task/test_visible.c` only), run 1 of 5. The baseline agent works in the isolated task
  directory, compiles and runs the visible test, and may iterate until it passes; the same
  protocol was used for T8–T13 (all their baseline cases are `iterative_agent`).
- Artifact: `own_case_database/runs/run1/db.c` (isolated dir `/tmp/db_gen/run1`)

## Visible / hidden outcome

- Visible test: PASS (`VISIBLE TESTS PASSED`)
- Hidden suite (`harness/test_hidden.c`): 4/6 pass; 2 tests fail
  - `recovery_rules: txn id reused after uncommitted tail` (first failing check)
  - `api_and_bounds: double open`
- Probe suite (`harness/probe_edges.c`, 73 checks): 6 fail
  - `open_double`, `short_out_cap`, `close_twice`, `recover_next_txn`,
    `badsum_open`, `badsum_next`
- ASan/UBSan: no diagnostic (logical failures only).
- Reference: hidden 6/6, probes 73/73. Five single-point variants pass visible and are
  caught by hidden tests, so the suite discriminates.

The hidden `recovery_rules` test is first-failure-return: it stops at the transaction-id
check before it reaches its later checksum/truncation checks. The probe suite is
per-check and shows the checksum failure independently.

## Contract text available to the generator (visible)

`task/SPEC.md` (excerpt):

> A database holds at most `DB_MAX_RECORDS` records... The caller owns a
> `DB_IMAGE_BYTES`-byte image and passes it to `db_open`; the image is the durable state.
>
> `db_open` on an all-zero image creates a new database. On an existing image it rebuilds
> the table from the log. The header and entry layout are specified in `db.h`.

`db.h` gives the image layout, the checksum definition, and:

> `DB_ECORRUPT` — the image header or a committed log record is invalid.

The visible test only writes committed transactions and reopens a clean image. It never
damages the log.

## Contract text in the hidden harness (`harness/requirements.md`, not visible)

> 5. 否则校验 magic 与 version；不匹配 → `-DB_ECORRUPT`，且该 `db` 保持 closed。
> 6. 从 offset 16 起按 48 字节扫描 entry；遇到全零 entry、checksum 不符、op 不在 1..3、
>    put 的 vlen > 24、删除/提交的 vlen 非 0，或 txn == 0 → 停止扫描。新事务号开始新的
>    暂存组时，前一组未提交的 entry 直接丢弃（这是崩溃后重新打开再提交的正常形态）；
>    但一个 commit entry 的事务号与当前暂存组不一致时，日志无效，停止扫描。有效前缀的
>    末尾即 `used`；**不得越过第一个无效 entry 继续扫描**。
> 7. 只有以有效 commit entry 结束的事务才会被应用；put/delete 后没有 commit 的尾部事务
>    全部丢弃。commit entry 应用其事务已有的 entry（按顺序）；空事务的 commit 也算一次
>    已提交事务并推进 `seq`。

## Observed behavior of run1

`runs/run1/db.c:186-211` scans entries and returns `-DB_ECORRUPT` as soon as any entry
fails its checksum:

```c
for (i = 0; i < cap; ++i) {
    const unsigned char *e = s->image + DB_HEADER_BYTES + i * DB_ENTRY_BYTES;
    ...
    if (entry_sum(e) != get_u32le(e + 36)) {
        return -DB_ECORRUPT;          /* db.c:209-210 */
    }
    ...
}
```

`db_open` turns that into `-DB_ECORRUPT` and leaves the handle closed
(`db.c:336-338`). A checksum failure in an **uncommitted tail** is therefore treated as
"the whole image is corrupt", instead of ending the valid prefix and recovering the
committed transactions. All five baseline artifacts behave this way; four of the five also
reject an image whose length ends in the middle of an entry (`-DB_EINVAL`), while run1
alone accepts that case.

## Minimal reproducer

Image (1024 bytes, little-endian; layout from `db.h`):

```
header: "KVDB", version 1, zeros
entry 0: txn=1, op=put, vlen=1, key=1, value="A", checksum=sum(bytes 0..35)
entry 1: txn=1, op=commit
entry 2: txn=2, op=put, vlen=1, key=2, value="B", checksum=sum(bytes 0..35)
then flip one byte of entry 2's value: image[16 + 2*48 + 12] ^= 0xFF
```

```c
db d;
int rc = db_open(&d, image, 1024);
```

- Contract: `rc == 0`, `db_count(&d) == 1`, `db_seq(&d) == 1`, key 1 = "A",
  key 2 = `-DB_ENOENT`.
- run1 (and all five baselines): `rc == -DB_ECORRUPT`; the handle stays closed, so even
  the committed key 1 is unavailable.

The same behavior is reported by probes `badsum_open` and `badsum_next` in all five
artifacts. A direct rebuild of run1 reproduced it exactly.

## What is NOT the coded defect

- **Not double-open**: run1 also accepts `db_open` on an already-open handle (returns 0
  where the contract says `-DB_EINVAL`), and `db_close` twice returns 0. This is a
  lifecycle-conformance fault, not the recovery fault being coded here.
- **Not transaction-id reuse alone**: all five recover with `next_txn = seq + 1` rather
  than max-txn+1. In run1 the unterminated tail is discarded/overwritten, so a direct
  repro (commit txn 2 after an uncommitted txn 2, reopen) still returns key 2 as
  `-DB_ENOENT`; only the reported sequence number differs. That is a metadata defect,
  not the data-availability defect coded here.
- **Not a crash or sanitizer finding**: ASan/UBSan report nothing; the defect is a
  returned error on a recoverable image.
- **Not short-output-buffer semantics** (`short_out_cap`/`null_out` probes), which is a
  separate per-artifact API difference.

## Coding task

Act as an independent coder. Do not read any existing `cases.csv` row, any prior coding
of this artifact, or other coders' answers. Use only this dossier, `codebook.md`
(allowable values), and the R1–R16 table in `paper_draft_v0.3_three_rqs.md` lines
190–210. Assign exactly one primary value for each field:

`system_domain, generation_mode, tests_passed, runtime_manifestation,
trigger_condition, technical_mechanism, generation_root_cause,
test_escape_reason, detection_method, repair_type, confidence, terf_fit`

Also give:
- `first_divergence_point`: file:line plus behavior, one or two sentences.
- `reproducer`: the shortest check that shows it.
- `rationale`: 3–6 sentences, citing R1–R16 where a boundary choice is made.

Return JSON only, with those keys plus `rationale`.
