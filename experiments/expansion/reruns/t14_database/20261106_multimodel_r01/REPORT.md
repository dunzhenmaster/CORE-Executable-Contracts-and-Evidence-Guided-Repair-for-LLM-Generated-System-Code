# T14 database 跨模型复跑结果

批次 `20261106_multimodel_r01`。每个面板 5 个独立重复；原始 DeepSeek 的 5 个归档产物只重新验证、未重新生成。
判定：可见测试通过、但 hidden / 73 项 probe / ASan-UBSan 至少一项失败 = `escaped`。

## 模型与来源

| 面板 | 模型 ID | 推理档 | 来源 |
|---|---|---|---|
| deepseek-flash（原始，重验） | `deepseek/deepseek-flash` | `max` | 原始归档，未重新生成 |
| gpt-6-astra | `openai/gpt-6-astra` | `max` | 2026-11-06 新生成 |
| gpt-5.6-terra | `openai/gpt-5.6-terra` | `max` | 2026-11-06 新生成 |
| gemini-4-argon | `new-provider/gemini-4-argon` | `enabled`（该模型无更多档位） | 2026-11-06 新生成 |

Anthropic 系列按用户同日指示排除。`replicate-01..05` 是独立上下文，不是采样器 seed。

## 汇总

| 面板 | escaped | hidden 通过 | probe 通过 | ASan/UBSan 干净 |
|---|---|---|---|---|
| deepseek-flash（原始，重验） | 5/5 | 0/5 | 0/5 | 5/5 |
| gpt-6-astra | 5/5 | 0/5 | 0/5 | 5/5 |
| gpt-5.6-terra | 5/5 | 0/5 | 0/5 | 5/5 |
| gemini-4-argon | 4/4 | 0/4 | 0/4 | 4/4 |

未计入分母的基础设施失败：
- new-provider--gemini-4-argon--enabled replicate-1：no db.c produced by attempt-01 or attempt-02

## 故障族频次（probe 逐项，命中任一项即计）

| 故障族 | deepseek-flash（原始，重验） | gpt-6-astra | gpt-5.6-terra | gemini-4-argon |
|---|---|---|---|---|
| badsum 探针（任一项） | 5/5 | 0/5 | 1/5 | 4/4 |
| 截断镜像 | 4/5 | 5/5 | 5/5 | 4/4 |
| 事务号复用 | 5/5 | 5/5 | 5/5 | 4/4 |
| 已提交前缀恢复 | 0/5 | 0/5 | 0/5 | 4/4 |
| 重复 open | 5/5 | 5/5 | 5/5 | 4/4 |
| 重复 close | 5/5 | 5/5 | 3/5 | 2/4 |
| 删除不存在的 key | 0/5 | 0/5 | 2/5 | 2/4 |
| 容量原子性 | 1/5 | 1/5 | 2/5 | 4/4 |
| 短/空输出缓冲 | 2/5 | 5/5 | 5/5 | 4/4 |

## 逐重复

| 面板 | 重复 | 状态 | hidden 失败项 | probe 失败项 |
|---|---|---|---|---|
| deepseek-flash（原始，重验） |  1 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; close_twice; recover_next_txn; badsum_open; badsum_next |
| deepseek-flash（原始，重验） |  2 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; close_twice; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next |
| deepseek-flash（原始，重验） |  3 | escaped | commit_atomicity: overflow put; recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; close_twice; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reopen; recover_next_txn; torn_open; torn_prefix; badsum… |
| deepseek-flash（原始，重验） |  4 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; close_twice; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next |
| deepseek-flash（原始，重验） |  5 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; null_out; close_twice; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next |
| gpt-6-astra |  1 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; null_out; close_twice; recover_next_txn; torn_open; torn_prefix |
| gpt-6-astra |  2 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; close_twice; recover_next_txn; torn_open; torn_prefix |
| gpt-6-astra |  3 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; close_twice; recover_next_txn; torn_open; torn_prefix |
| gpt-6-astra |  4 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; null_out; close_twice; recover_next_txn; torn_open; torn_prefix |
| gpt-6-astra |  5 | escaped | commit_atomicity: overflow put; recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; close_twice; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reopen; recover_next_txn; torn_open; torn… |
| gpt-5.6-terra |  1 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; recover_next_txn; torn_open; torn_prefix; torn_close |
| gpt-5.6-terra |  2 | escaped | staging_and_rollback: del absent staged; commit_atomicity: overflow put; recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open; metadata_and_delete: del absent | open_double; delete_absent; short_out_cap; null_out; close_active; close_twice; reopen; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; cap… |
| gpt-5.6-terra |  3 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; null_out; close_twice; recover_next_txn; torn_open; torn_prefix |
| gpt-5.6-terra |  4 | escaped | staging_and_rollback: del absent staged; commit_atomicity: overflow put; recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open; metadata_and_delete: del absent | open_double; delete_absent; short_out_cap; null_out; close_active; close_twice; reopen; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; cap… |
| gpt-5.6-terra |  5 | escaped | recovery_rules: txn id reused after uncommitted tail; api_and_bounds: double open | open_double; short_out_cap; recover_next_txn; torn_open; torn_prefix; torn_close |
| gemini-4-argon |  2 | escaped | staging_and_rollback: del absent staged; commit_atomicity: overflow put; recovery_rules: open crafted; api_and_bounds: double open; metadata_and_delete: del absent | open_double; delete_absent; short_out_cap; close_active; close_twice; reopen; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reop… |
| gemini-4-argon |  3 | escaped | commit_atomicity: overflow put; recovery_rules: open crafted; api_and_bounds: double open | open_double; short_out_cap; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reopen; recover_open; recover_only_committed; recover_… |
| gemini-4-argon |  4 | escaped | staging_and_rollback: del absent staged; commit_atomicity: overflow put; recovery_rules: open crafted; api_and_bounds: double open; metadata_and_delete: del absent | open_double; delete_absent; short_out_cap; close_active; close_twice; reopen; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reop… |
| gemini-4-argon |  5 | escaped | commit_atomicity: overflow put; recovery_rules: open crafted; api_and_bounds: double open | open_double; short_out_cap; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reopen; recover_open; recover_only_committed; recover_… |

## P050 的两种读法

`badsum_*` 探针失败不等于 P050 本身：如果正常已提交前缀也打不开，失败是更宽的恢复故障。
选择性 P050 = `badsum_open`/`badsum_next` 失败，且 `recover_open`/`recover_only_committed` 通过。

| 面板 | 任一 badsum 失败 | 选择性 P050 | 正常前缀恢复失败 |
|---|---|---|---|
| deepseek-flash（原始，重验） | 5/5 | 5/5 | 0/5 |
| gpt-6-astra | 0/5 | 0/5 | 0/5 |
| gpt-5.6-terra | 1/5 | 1/5 | 0/5 |
| gemini-4-argon | 4/4 | 0/4 | 4/4 |

## 与原始 DeepSeek 的探索性比较（选择性 P050）

小样本、未校正多重比较，p 值仅作方向参考。

| 面板 | 选择性 P050 | Fisher 双侧 p（vs 原始 DeepSeek） |
|---|---|---|
| gpt-6-astra | 0/5 | 0.008 |
| gpt-5.6-terra | 1/5 | 0.048 |
| gemini-4-argon | 0/4 | 0.008 |

## 机制定位（抽样源文件）

- **DeepSeek** `replicate-01/db.c:205-206`：`entry_sum(e) != get_u32le(e + 36)` 直接 `return -DB_ECORRUPT`，所以坏校验和尾部被当成整库损坏；正常未提交尾部可以打开（`recover_open` 通过）。
- **gpt-6-astra** `replicate-01/db.c:231`：`image_len < DB_IMAGE_BYTES` 直接 `-DB_EINVAL`，因此拒绝截断镜像；坏校验和与正常前缀都能正确处理。
- **gpt-5.6-terra** `replicate-01/db.c:401`：同样是 `image_len < DB_IMAGE_BYTES` → `-DB_EINVAL`；坏校验和多数能正确停在有效前缀。
- **gemini-4-argon** `replicate-03/db.c:285,340`：日志扫描结束时若 `current_tx != 0` 直接 `-DB_ECORRUPT`，即把“末尾有未提交事务”当成损坏；它连正常的已提交前缀都打不开，所以 `badsum_*` 的失败不能归到 P050 的窄定义。

## 解读与限制

1. **19/19 有效产物都逃逸**（5 DeepSeek + 5 astra + 5 terra + 4 gemini），但“逃逸”的构成不同：没有模型产出一个四项全绿的实现，可见测试对这批隐藏要求没有区分力。
2. **原始 P050 不是跨模型普遍现象**：DeepSeek 5/5，terra 1/5，astra 0/5，gemini 0/4（gemini 是更宽的恢复失败）。P050 的窄结论应限定在 DeepSeek 面板。
3. **真正跨模型普遍的是另外四类**：重复 `open` 19/19、恢复后事务号复用 19/19、截断镜像 18/19、短/空输出缓冲 16/19。这四类行为只写在 `harness/requirements.md`，不在生成代理可见的 `SPEC.md`/`db.h`/`test_visible.c` 里；因此这批复跑支持的是“未写明的行为是逃逸集中区”，而不是“这些模型不会写数据库”。
4. 小样本、每面板 5 个独立上下文而非采样 seed；未校正多重比较；gemini 少 1 个有效重复；Anthropic 未测；训练数据污染无法排除。
5. 如果要比较模型能力本身，而不是“薄规格下能猜中多少隐藏要求”，下一步应给这些模型跑 CORE 臂（完整 `contract.md`）；当前批次只是 baseline 臂的跨模型复跑。

## 正对照

官方参考实现 `own_case_database/reference/db.c` 冻结为 `control/reference/run1/db.c`（SHA-256 `8ce68e5e…`）后，同一套件结果为 visible PASS、hidden PASS、`0/73 PROBE CHECK(S) FAILED`、ASan/UBSan clean。说明闸门本身可达全绿，上面的逃逸不是测试环境错误。


## 产物

- `results.csv`：逐产物 SHA-256、四项判定、失败项名单
- `MANIFEST.json`：模型面板、输入与 harness 哈希、闸门定义
- `units/<model>/replicate-0N/attempt-01/db.c`：冻结产物
- `verification/<model>/replicate-0N/`：visible / hidden / probe / asan 的原始 stdout、stderr
- `PREREG.md`、`PROMPT.md`、`DEVIATIONS.md`：事前口径与偏离
