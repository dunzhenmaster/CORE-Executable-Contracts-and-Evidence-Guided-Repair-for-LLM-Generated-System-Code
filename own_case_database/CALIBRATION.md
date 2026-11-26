# T14 database：标定

日期：2026-10-31。任务：带 WAL 的单文件事务 KV 存储（`db.h`），域 `database`。

## 参考实现

- `reference/db.c`：12 条记录、12 个暂存操作、21 个日志 entry（16 字节头 + 21×48）；
  事务暂存/回滚、read-your-writes、提交时表容量与日志容量检查、只恢复有 commit 的
  事务、遇到坏 checksum/截断 entry 停止扫描并保留已提交前缀。
- 标定：visible PASS、hidden 6/6、探针 73/73、ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `rollback_noop` | rollback 不清活动事务 | PASS | `staging_and_rollback`、`commit_atomicity` | 11 |
| `recovery_no_checksum` | 恢复不校验 entry checksum | PASS | `recovery_rules` | 1 |
| `delete_ignored` | 提交/恢复时忽略 delete | PASS | `commit_and_reopen`、`metadata_and_delete` | 4 |
| `staged_get_hidden` | `db_get` 不读暂存表 | PASS | `staging_and_rollback`、`commit_atomicity`、`api_and_bounds` | 5 |
| `next_txn_from_seq` | 恢复后事务号 = seq+1（忽略未提交尾部） | PASS | `recovery_rules` | 1 |

5/5 变体可见通过，且都被目标隐藏测试抓住；`make_variants.py` 用字面替换生成，每个补丁
断言只命中一次。

## 已标定的故障类别

- 事务暂存与 read-your-writes
- rollback 的恢复语义
- 提交的原子性（表满/日志满，不部分写入）
- 恢复边界（只应用有 commit 的事务；坏 checksum/截断尾部停止扫描）
- 事务号分配与 reopen 后的 seq
- API 生命周期（double open/close、closed 后调用、短输出缓冲）
- delete 的提交与计数

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + db.h + test_visible.c），模型 deepseek-flash；
隔离目录 `/tmp/db_gen/run1-5`，产物在 `runs/runN/db.c`。逐产物复验 visible + hidden +
探针 + ASan。详见 `run_log.md` §2。
