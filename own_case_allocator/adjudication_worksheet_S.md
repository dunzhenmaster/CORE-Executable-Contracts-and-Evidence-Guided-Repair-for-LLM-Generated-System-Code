# 裁决工作表：P015–P024 双编码分歧（2026-10-14）

## 1. 背景与原则

- 编码者 A：`cases.csv`（T2 scheduler 原始编码）；编码者 B：`cases_coderB_scheduler.csv`（独立上下文，仅依据 `second_coder_package_S.md` 的原始证据档案 + codebook v1.1/v1.4，未接触任何既有标签、`cases.csv`、`run_log.md` 或 harness 源码；交回时已声明）。
- 分歧规模（裁决前）：`technical_mechanism` 6 条、`generation_root_cause` 5 条、`test_escape_reason` 6 条、`runtime_manifestation` 9 条、`tests_passed` 10 条；其余字段全一致。
- 原则：以 codebook 既有定义为准；定义不足时补充规则（写入 codebook **v1.5**）并记录；裁决须能解释"B 为何可辩"，不得简单以多数或权威定案。分歧先按 **替换型（互相冲突）/ 增补型（一方是另一方的真子集）** 分类，增补型优先取并集，替换型按规则定案。

## 2. 分歧分类

| 字段 | 案例 | A | B | 类型 | 裁决 |
|---|---|---|---|---|---|
| `technical_mechanism` | P016/P018/P020/P021/P023 | `incorrect_ownership` | `state_machine_error` | 替换型 | 维持 A |
| `technical_mechanism` | P024 | `state_machine_error` | `missing_error_handling` | 替换型 | 维持 A |
| `generation_root_cause` | P016/P018/P020/P021/P023 | `underspecified_requirement` | `feature_isolation` | 替换型 | **采纳 B** |
| `runtime_manifestation` | P015/P017/P019/P022 | `wrong_output` | `wrong_output;silent_error` | 增补型 | **采纳并集** |
| `runtime_manifestation` | P016/P018/P020/P021/P023 | `wrong_output` | `wrong_output;resource_leak` | 增补型 | 维持 A |
| `test_escape_reason` | P016/P018/P020/P021/P023 + P024 | `visible_tests_too_narrow` | `visible_tests_too_narrow;no_hidden_composition_test` | 增补型 | 维持 A |
| `tests_passed` | 全部 10 条 | `visible_test` | `visible_test;compilation` | 增补型 | 维持 A（语料口径） |

## 3. 逐类裁决与规则

### R9 `technical_mechanism`：`incorrect_ownership` vs `state_machine_error`（P016/P018/P020/P021/P023）

- B 的意见：任务生命周期缺 ZOMBIE→可复用的转移，属状态机错误。
- **裁决：维持 A 的 `incorrect_ownership`。**
- 依据：查参考实现 `own_case_scheduler/reference/scheduler.c`，正确实现并未增加任何状态**转移**——`sched_exit` 仍把槽位置为 ZOMBIE，ZOMBIE 也不再变回 READY；它只是在 `sched_spawn` 的槽位搜索里把 ZOMBIE 与 UNUSED 一并**视为可再分配**：

  ```c
  /* a slot whose task exited is reusable */
  if (g_slots[i].state != SCHED_UNUSED && g_slots[i].state != SCHED_ZOMBIE) continue;
  ```

  即状态枚举与转移语义本身没错，错的是"哪些槽位可被再分配"这一**归属/回收判定**：已退出任务占用的槽位（一个已无 owner、待归还的对象）从未归还给池。这正是 codebook 未定义、但 E025/E029 与 P008 已在用的 `incorrect_ownership`（资源所有者不再持有、却未被归还/重复归还）。
- v1.5 规则 R9：`incorrect_ownership` = 资源所有权/归属记账错误（该归还的未归还、重复释放、非持有者释放；状态枚举正确）；`state_machine_error` = 显式状态机的状态转移/生命周期/终止语义错误。判据落在"分配/回收判定"处标前者，落在"状态转移/终止语义"处标后者。
- 说明：v1.1 的 `incorrect_ownership` 只有取值没有定义，是本轮双编码暴露的 codebook 缺口，R9 补齐。

### R9（续）`technical_mechanism`：P024 `state_machine_error` vs `missing_error_handling`

- B 的意见：`sched_run` 缺"无 READY 也无 SLEEPING 即停止"的分支，属缺失错误处理（R1：缺错误分支且无假设性变换）。
- **裁决：维持 A 的 `state_machine_error`。**
- 依据：被省略的不是**错误分支**（没有待检的错误返回值/NULL/失败码），而是**终止条件**——`sched_run` 在系统已静止时仍继续推进时钟（`for (n = 0; n < max_ticks; n++) { g_tick++; ... }`，无 quiescence 判断），返回 10 而非 0。R1 明确把 `missing_error_handling` 限定在"缺错误分支且不存在假设性变换（如未检查返回值/NULL、错误路径返回成功）"，而这里既无错误输入也无错误路径，是**显式状态机的终止语义**错误，落在 codebook `state_machine_error` 的定义（"状态转移、生命周期或状态一致性不正确"）内。这也是语料首条 `state_machine_error`（E 系列 0 条）。

### R3 补充：`generation_root_cause`：`underspecified_requirement` vs `feature_isolation`（P016/P018/P020/P021/P023）

- A 的意见：薄 prompt 未给出"退出任务槽位可复用"这条规则，生成物也没有对应分支 → R3a。
- B 的意见：`sched_spawn` 与 `sched_exit` 各自局部正确，只有二者协作（容量耗尽 + 退出 + 再生成）才失败 → R3b。
- **裁决：采纳 B 的 `feature_isolation`。**
- 依据：R3a、R3b 的措辞在"留白规则 + 需组合触发"的案例上**同时成立**，v1.4 未给优先级。补 R3 优先级规则（v1.5）：若**单次调用、单个输入**即可暴露故障 → R3a；若故障只在**两个不同特性协作**后才出现 → R3b。据此，同批的优先级夹取（单次 `sched_spawn(fn,NULL,-1)` 即失败）与 P024（单次 `sched_run(10)` 即失败）保持 R3a `underspecified_requirement`（A、B 本就一致）；槽位复用需容量耗尽 + 退出 + 再生成三步协作才出现，标 R3b `feature_isolation`。这与 P 系列的既有裁决一致（P005/P010/P011 同因"需组合才触发"标 `feature_isolation`）。"组合触发"这一事实由 `trigger_condition = composed_features` 承担，不与根因层重复计数。

### R8 `runtime_manifestation`：`silent_error`（P015/P017/P019/P022）

- B 的意见：越界优先级被静默夹取后继续，无任何错误信号 → 加 `silent_error`。
- **裁决：采纳 B，改为 `wrong_output;silent_error`。**
- 依据：非法值被**静默归一化**成合法值并继续执行，是"把非法状态改成表面合法值"的典型表现；语料已有 `wrong_output;silent_error` 组合先例（E001、E031）。两条标签均有直接证据（返回值错 = `wrong_output`；无错误信号、调用返回成功 = `silent_error`），按 R5 的并集口径采纳。

### R8（续）`runtime_manifestation`：`resource_leak`（P016/P018/P020/P021/P023）

- B 的意见：ZOMBIE 槽位永不回收 → 加 `resource_leak`。
- **裁决：维持 A 的 `wrong_output`。**
- 依据：R8 写死字面判据——`resource_leak` 要求**直接观测到资源（动态分配的内存/句柄/fd）申请后未释放**。任务槽位是固定静态表的一项，未被"申请"，只是记账上不再可分配；其直接观测到的症状是**申请接口返回失败**（`sched_spawn` 返回 `SCHED_TID_NONE`），即 `wrong_output`。与 P008 一致（整个空闲池被一个块占有、后续分配失败 → `wrong_output`，两位编码者当时均未标 `resource_leak`）。B 的读法可辩（"容量不回收"确实像泄漏），但为保持语料一致，按字面判据维持。

### R11 `test_escape_reason`：`no_hidden_composition_test`（P016/P018/P020/P021/P023 + P024）

- B 的意见：这两类故障没被隐藏套件报出 → 加 `no_hidden_composition_test`。
- **裁决：维持 A 的 `visible_tests_too_narrow`。**
- 依据：`no_hidden_composition_test` 的判据是"**不存在**覆盖该组合的隐藏测试"，不是"隐藏测试没报出来"。事实上隐藏套件**有**对应测试：`test_exit_and_capacity` 的 "capacity, then slot reuse" 段直接检查槽位复用（run4 的隐藏套件就报了 `the slot of an exited task was not reusable`），`test_priority_order`/`test_sleep_timing`/`test_exit_and_capacity`/`test_long_run_and_edges` 也直接检查 `sched_run` 的提前停止。B 看到的"没报出来"是**检测工具**的遮蔽效应：隐藏套件在测试函数**首个失败 check 处即返回**，run1–run3 因此把槽位复用挡在优先级失败之后。该事实记入 `coder_notes` 与 `detection_method`，不作为逃逸原因。
- v1.5 规则 R11：区分"无隐藏测试"（逃逸原因）与"隐藏测试首错即返导致遮蔽"（检测/工具问题）。

### R10 `tests_passed`：`compilation`（全部 10 条）

- B 的意见：产物先通过编译再通过可见测试 → `compilation;visible_test`。
- **裁决：维持 A 的 `visible_test`。**
- 依据：B 的标签集是 A 的真超集（增补型），事实无误但非"有信息量的门"：任何被编码为 TERF 的产物必然编译通过，列出 `compilation` 不区分案例。与 E 系列、P 系列 24 行口径一致。
- v1.5 规则 R10：`tests_passed` 只列"若不过就不会成为 TERF"的行为门（本项目统一为 `visible_test`），`compilation` 作为隐含前提不单列。

## 4. 对 `cases.csv` 的修改

共 9 行改动（每行在 `coder_notes` 追加裁决说明）：

| case | 字段 | 由 | 改为 | 规则 |
|---|---|---|---|---|
| P015, P017, P019, P022 | runtime_manifestation | wrong_output | wrong_output;silent_error | R8 |
| P016, P018, P020, P021, P023 | generation_root_cause | underspecified_requirement | feature_isolation | R3 优先级 |

未改动（裁决复核后成立）：槽位 5 条的机制维持 `incorrect_ownership`（R9）、表现维持 `wrong_output`（R8）、逃逸原因维持 `visible_tests_too_narrow`（R11）；P024 的机制维持 `state_machine_error`（R9）；P022 的机制 `incorrect_assumption;missing_error_handling` 两位编码者本就一致（R1 复核成立：越界优先级被静默归一化 → `incorrect_assumption`；未检查 `fn == NULL` → `missing_error_handling`）。

## 5. 遗留与限制

- 裁决后仍未收敛的字段：`technical_mechanism`（4/10）、`test_escape_reason`（4/10）、`runtime_manifestation`（5/10）、`tests_passed`（0/10）。除 `technical_mechanism`/`runtime_manifestation` 的槽位类属替换型外，其余均为**增补型**（B 的标签集是 A 的真超集）——B 的表按 v1.5 之前编码，保留作独立性记录，不追溯修改。
- 模型归因（2026-10-15 更正）：本批二次编码（coder B）的实际模型 = 派发时的会话模型 **deepseek-flash**（`Agent` 子代理跑在会话模型上、无法指定模型，实测确认）。编码者 A（一次编码）为生成该批的会话主代理，模型未单独存档（表内 `model_name` 记的是生成产物的模型）。两者均非人类编码者，正式论文仍需真人第二编码者按 codebook v1.5 复核。（`cases_coderB_scheduler_v4pro.csv` 为 deepseek-v4-pro 上的辅助复标，不作为本文件依据。）
- B 只看到 A 摘选的证据档案（含探针原始输出与源码节选），存在证据选择偏差；两处新暴露的边界（`incorrect_ownership` 无定义、R3a/R3b 无优先级）说明本方法在**暴露 codebook 歧义**上是有效的。
- R11 揭示一类**工具层**问题：隐藏套件"首错即返"会遮蔽同产物内的后续故障，是未来 CORE harness 必须修的点（测试函数应累积全部失败而非首错即返）。
