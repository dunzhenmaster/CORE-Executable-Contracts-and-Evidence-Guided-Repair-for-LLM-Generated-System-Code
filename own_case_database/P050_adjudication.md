# P050 双编码与裁决

日期：2026-10-31。案例：T14 database，run1（deepseek-flash baseline）。
输入：`P050_dossier.md`（同一档案）、`codebook.md`、R1–R16 表；两个编码者互不可见，
均被禁止读取 `cases.csv` 与既有编码。两个编码者都独立重跑了 visible 与最小复现。

## 1. 两编码结果

| 字段 | 编码 A（deepseek-flash） | 编码 B（deepseek/deepseek-v4-pro） | 裁决 |
|---|---|---|---|
| system_domain | database | database | database |
| generation_mode | iterative_agent | iterative_agent | iterative_agent |
| tests_passed | visible_test | visible_test | visible_test |
| runtime_manifestation | wrong_output | wrong_output | wrong_output |
| trigger_condition | malformed_input | malformed_input | malformed_input |
| technical_mechanism | state_machine_error | state_machine_error | state_machine_error |
| generation_root_cause | underspecified_requirement | underspecified_requirement | underspecified_requirement |
| test_escape_reason | fault_not_injected | visible_tests_too_narrow | **fault_not_injected** |
| detection_method | hidden_test | hidden_test | hidden_test |
| repair_type | no_fix | no_fix | no_fix |
| confidence | high | high | high |
| terf_fit | yes | yes | yes |

**一致率：11/12 分类字段**（唯一分歧 `test_escape_reason`）。两者对 first divergence
（`runs/run1/db.c:209-210`）、机制、根因和最小复现完全一致。

## 2. 分歧裁决

`test_escape_reason`：A 判 `fault_not_injected`，B 判 `visible_tests_too_narrow`。
该故障只有在镜像被损坏（未提交尾部的一个 value 字节被翻转）时才出现；可见测试只提交
合法事务并 reopen 干净镜像，**没有注入损坏/截断**。`visible_tests_too_narrow` 也成立，
但 `fault_not_injected` 更精确地命名了缺失的测试条件（不是少覆盖一条普通路径，而是
没有构造损坏镜像）。按 codebook“逃逸原因应解释为什么之前门没发现”的要求，裁决
`fault_not_injected`；B 的读法保留在本文件与 `coding_P050_coderB.json`。

## 3. 最终编码

```text
system_domain            database
generation_mode          iterative_agent
tests_passed             visible_test
runtime_manifestation    wrong_output
trigger_condition        malformed_input
technical_mechanism      state_machine_error
generation_root_cause    underspecified_requirement
test_escape_reason       fault_not_injected
detection_method         hidden_test
repair_type              no_fix
confidence               high
terf_fit                 yes
```

- first divergence：`runs/run1/db.c:209-210`，`load_image` 在第一个 checksum 不符的 entry
  上返回 `-DB_ECORRUPT`（即使它在未提交尾部），而不是在此结束有效前缀；`db_open`
  `db.c:336-338` 传播该错误并保持 closed。已提交的数据因此不可读。
- 最小复现：镜像 header + txn1 put key1 "A" + txn1 commit + txn2 put key2 "B"（未提交），
  翻转 `image[16+2*48+12]`；契约要求 `db_open=0, count=1, seq=1`、key1="A"、key2=ENOENT；
  run1 返回 `-DB_ECORRUPT`。
- 证据边界：hidden `recovery_rules` 首错先报 txn 号复用，遮蔽了后续 checksum 检查；本 case
  的独立证据是逐项探针 `badsum_open` / `badsum_next`（5/5 产物失败）+ 最小复现。
- 不编码的次要问题：5/5 double open 返回 0、close twice 返回 0（API 生命周期口径）；
  5/5 恢复后 `next_txn=seq+1`（run1 会截断尾部，复现显示未提交 key 不会复活，只是元数据
  契约不符）；run3 在 `db_put` 阶段就报表满（单产物、容量检查时机）；run1/5 短输出缓冲
  处理不同。均记录在 `run_log.md` §2.2，不混入 P050。

## 4. 同批其他产物

5/5 基线都返回 `-DB_ECORRUPT` 于损坏的未提交尾部（探针 `badsum_open`/`badsum_next`），
所以 P050 是 5/5 的共同 fault，不是单产物偶发。4/5 还拒绝长度截断在 entry 中间的镜像
（`-DB_EINVAL`）；该路径依赖调用者传入的长度，证据较弱，未编码。
