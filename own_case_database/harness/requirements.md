# 完整契约（hidden，T14 database）

本文件与 `test_hidden.c`、`probe_edges.c` 同源。薄 prompt 只给 `task/SPEC.md` +
`task/db.h` + `task/test_visible.c`；以下规则不在生成物可见处。

## 1. 通用

1. `d == NULL`、`image == NULL`、`image_len < 16` → `-DB_EINVAL`。已 open 的 `db`
   再次 `db_open` → `-DB_EINVAL`。closed 后除 `db_open` 外的任何调用 → `-DB_EINVAL`。
2. 所有错误返回负的 `-DB_*`；`db_get`/`db_count`/`db_seq`/`db_commit` 成功时分别返回
   长度、记录数、序列号、提交序列号。`db_commit` 的序列号从 1 开始单调递增。
3. `db_get` 的 `out_len` 必须非 NULL；任何失败都把 `*out_len` 置 0。

## 2. open / recovery

4. 镜像前 16 字节全零 → 视为新库：把整个 `image_len` 清零，写 magic `KVDB`、version 1，
   `used = 16`，表空，`seq = 0`，下一事务号 = 1。
5. 否则校验 magic 与 version；不匹配 → `-DB_ECORRUPT`，且该 `db` 保持 closed。
6. 从 offset 16 起按 48 字节扫描 entry；遇到全零 entry、checksum 不符、op 不在 1..3、
   put 的 vlen > 24、删除/提交的 vlen 非 0，或 txn == 0 → 停止扫描。新事务号开始新的
   暂存组时，前一组未提交的 entry 直接丢弃（这是崩溃后重新打开再提交的正常形态）；但
   一个 commit entry 的事务号与当前暂存组不一致时，日志无效，停止扫描。有效前缀的末尾
   即 `used`；**不得越过第一个无效 entry 继续扫描**。
7. 只有以有效 commit entry 结束的事务才会被应用；put/delete 后没有 commit 的尾部事务
   全部丢弃。commit entry 应用其事务已有的 entry（按顺序）；空事务的 commit 也算一次
   已提交事务并推进 `seq`。
8. 恢复后 `seq` = 已提交事务的最大事务号；`next_txn` = 有效前缀中出现过的最大事务号 + 1
   （包括未提交尾部），使新事务不复用旧号。
9. 已提交日志若应用后超过 `DB_MAX_RECORDS`，该镜像视为 corrupt（`-DB_ECORRUPT`）。

## 3. 事务与表

10. `db_begin` 要求 open 且无活动事务；否则 `-DB_EINVAL`。成功后暂存表为空。
11. `db_put` 要求 open、活动事务；`len <= 24`，`len > 0` 时 `val != NULL`；否则
    `-DB_EINVAL`。`db_del` 只要求 open、活动事务。暂存操作达到 `DB_MAX_OPS` 后，下一次
    put/del → `-DB_EFULL`，暂存表和镜像都不变。删除不存在的 key 在暂存阶段合法。
12. `db_get` 先按逆序查暂存表：最近的 put 返回其值，最近的 delete 返回 `-DB_ENOENT`
    （即使已提交表里有该 key）；没有暂存命中则查已提交表。缺失 → `-DB_ENOENT`。
    值的 `len > out_cap` → `-DB_EINVAL` 且不写 `out`；`len > 0 && out == NULL` →
    `-DB_EINVAL`；零长度值成功返回 0（`out` 可为 NULL），`*out_len = 0`。
13. `db_count` 只数已提交记录，不含暂存；`db_seq` 是最后一次成功提交的事务号，
    无提交时为 0。
14. `db_close` 丢弃活动事务；之后可再次 `db_open` 同一 `db`，状态完全从镜像重建。

## 4. commit / rollback

15. `db_commit` 要求 open、活动事务。先模拟按顺序应用暂存操作：若结果记录数 >
    `DB_MAX_RECORDS` → `-DB_EFULL`；若 `used + (nops + 1) * 48 > image_len` →
    `-DB_ENOSPC`。两种失败都**保持事务活动、暂存表和镜像逐字节不变**，调用者可
    rollback 或重试。
16. 成功 commit：按顺序把暂存 entry 和一条 commit entry 写入镜像，应用暂存操作到已提交表，
    `seq = 本事务号`，`next_txn++`，清除活动事务，返回本事务号。
17. 空事务 commit 合法：只写一条 commit entry，推进 `seq`，返回该序列号。
18. `db_rollback` 要求 open、活动事务；清空暂存表、事务结束、镜像不变。无活动事务 →
    `-DB_EINVAL`。

## 5. 错误优先级

19. 先检查 `d`/closed，再检查活动事务，再检查参数（put 的 len/val、get 的 out/out_len）。
    closed 状态优先于一切参数错误。
