# T14 database run log

## 1. 标定（2026-10-31）

- 参考：visible PASS、hidden 6/6、探针 73/73、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。
- 套件：16 字节头 + 48 字节 entry、12 记录、12 暂存操作、21 entry 日志；事务提交/回滚、
  read-your-writes、提交容量原子性、只恢复有 commit 的事务、坏尾部停止扫描。

## 2. 生成批次（5 个独立基线，deepseek-flash，薄 prompt）

隔离目录 `/tmp/db_gen/runN/task/`（SPEC + db.h + test_visible），产物归档
`runs/runN/db.c`。**5/5 可见通过，5/5 hidden 失败**（本域无干净产物）。

### 2.1 主控复验（独立目录重建）

| run | visible | hidden | 探针 | ASan diag | 主要失败 |
|---|---|---|---|---|---|
| 1 | PASS | 2/6 失败 | 6/73 | 0 | `recovery_rules`（txn 号复用）、`api_and_bounds`（double open）；探针 `short_out_cap`、`badsum_*` |
| 2 | PASS | 2/6 失败 | 7/73 | 0 | 同 run1，另 `torn_open`、`badsum_*` |
| 3 | PASS | 3/6 失败 | 17/73 | 0 | 另 `commit_atomicity`（表满在 `db_put` 就报 EFULL）、容量探针、`torn_*` |
| 4 | PASS | 2/6 失败 | 7/73 | 0 | 同 run2 |
| 5 | PASS | 2/6 失败 | 9/73 | 0 | 同 run2，另 `short_out_cap`、`null_out` |

hidden 是首错即返：`recovery_rules` 对 5/5 都先报“未提交尾部之后的事务号被复用”，
把后面的坏 checksum/截断检查遮蔽了；探针逐项确认这些产物**同样**在坏 checksum 上失败。

### 2.2 共同 fault：把可恢复的损坏尾部当成整库 corrupt

- 镜像：txn1 put key1 + commit；txn2 put key2（未提交），把 key2 的 value 字节翻一位。
- 契约（requirements §2.6/§2.7）：扫描到第一个 checksum 不符的 entry 停止，保留已提交前缀；
  未提交尾部丢弃，`db_open` 成功，`count=1, seq=1`。
- 5/5 产物的 `db_open` 直接返回 `-DB_ECORRUPT`（run1 `db.c:209-210`，其余同型），数据库
  不可打开，已提交数据也读不到。探针 `badsum_open`/`badsum_next` 5/5 失败。
- 4/5 还对“镜像长度在 entry 中间截断”返回 `-DB_EINVAL`（run1 是唯一接受前缀的）；这条
  关于调用者传入长度，证据较弱，不作为主 case。
- 次要共同问题：5/5 `db_open` 在已 open 时返回 0 而不是 `-DB_EINVAL`；5/5 `db_close` 二次
  调用返回 0；5/5 恢复后 `next_txn = seq+1` 而不是 max txn+1。前两条是 API 生命周期口径，
  第三条在“未提交尾部被截断”的实现下不造成数据复活（复现显示 key2 不会回来），因此都
  不单独编码为 P050。
- 单产物差异：run3 在 `db_put` 阶段就按最终表容量报 `-DB_EFULL`（契约要求 commit 时才
  EFULL，put 只受暂存上限约束）；run1/run5 对短输出缓冲的处理与契约不同。

### 2.3 编码决定

主 case **P050 = 恢复策略：坏尾部导致 `-DB_ECORRUPT`，而不是保留已提交前缀**。
证据：5/5 探针 `badsum_open`、`badsum_next`；最小复现见 `P050_dossier.md`。hidden 的
`recovery_rules` 因首错先报 txn 号，不能单独作为该 fault 的第一证据，dossier 会说明。
