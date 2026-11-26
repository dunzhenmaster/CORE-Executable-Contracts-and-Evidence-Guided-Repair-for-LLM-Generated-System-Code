# 裁决工作表：P025–P030 双编码分歧（T3 syscall，2026-10-15）

## 1. 背景与原则

- 编码者 A：`cases.csv`（glm-5.3-flash 批次的一次编码）；编码者 B：`cases_coderB_syscall.csv`（**deepseek-v4-pro**，经 `CreateWorkflow` 的 `subagent_model` 显式指定；独立上下文，仅依据输入包与 codebook v1.5；交回时已声明未读禁读文件）。
- 分歧（本轮，裁决前）：`runtime_manifestation` 2/6、`trigger_condition` 4/6、`generation_root_cause` 4/6、`technical_mechanism` 5/6；其余字段 1.000。

### 1.1 必须先披露：v1 输入包的一处错误（本报告的方法学前提交）

- 一次编码（A）在 `coder_notes` 里写明"头文件把整段区间模型写明了（*an address is a user pointer only if the whole range it designates lies inside the registered region*）"。
- 我写输入包时照抄了套件 `run_log.md` 的表述，**误把"POP 的整段区间校验"也列进"只写在隐藏 oracle 里的边缘规则"**。coder B 据此把 6 条根因全答成 `underspecified_requirement`，与 A 的 `misunderstood_spec` 得到 **0/6** 的假冲突。
- 处置：输入包改为 **v1.1**（明确区分"薄头文件已写明"与"oracle-only"），在 deepseek-v4-pro 上**重跑**该 coder；v1 表存档为 `cases_coderB_syscall.v1_dossier_defect.csv`。重跑后根因一致率 **0/6 → 4/6**，P025/P026/P027/P029 四条**转为一致**（双方都判 `misunderstood_spec`）。
- 结论：**该 0/6 是输入包缺陷造成的，不是编码分歧**；本节保留作方法学记录——证据包对"规则写在哪儿"的描述会直接决定根因层的一致性，这本身是一条可报告的经验。

## 2. 分歧分类（重跑后的 B 表）

| 字段 | 案例 | A | B | 类型 | 裁决 |
|---|---|---|---|---|---|
| `generation_root_cause` | P028 | `missing_corner_case` | `underspecified_requirement` | 替换型 | **采纳 B** |
| `generation_root_cause` | P030 | `missing_corner_case` | `underspecified_requirement;misunderstood_spec` | 替换型 | 取并集（部分采纳） |
| `runtime_manifestation` | P025/P026/P027/P029 | `wrong_output` | `wrong_output;silent_error` | 增补型 | **采纳 B（并集）** |
| `trigger_condition` | P028/P030 | `composed_features` | `malformed_input` | 替换型 | 维持 A |
| `technical_mechanism` | P030 | `missing_error_handling` | `missing_error_handling;incorrect_assumption` | 增补型 | 维持 A |

## 3. 逐类裁决与规则

### R13 `generation_root_cause`：P028、P030

- **P028 采纳 B 的 `underspecified_requirement`。** 依据：薄头文件写明的是 `SYS_LIMIT` 的取值域（1..`SYS_MAX_STAGING`），**没有**写"容量不得小于已暂存字节数"；run3 的 `SYS_LIMIT` 既没有该分支，也不是"写了却被绕过"。按 v1.6 R13 的判据顺序（先问规则写没写进 agent 可见处），规则未写 + 无分支 → R3a。A 的 `coder_notes` 自己写的是"inferable from that invariant but **is not stated** in the thin prompt, so this is a missing corner rather than a **spec misreading**"——A 只在 `missing_corner_case` 与 `misunderstood_spec` 之间做了比较，漏掉了 `underspecified_requirement` 这一支；按 R13 补齐后 B 的归属更准。
- **P030 取并集 `missing_corner_case;underspecified_requirement`。** 该条同时有两处缺口：(a) 容量 0——"至少为 1"是**写明**的规则，run4 写了上界检查却用 `< 0` 漏掉边界 0，属 R13 的"写了却被边界条件绕过" → `missing_corner_case`；(b) 容量小于已暂存——规则未写 → `underspecified_requirement`。**B 的 `misunderstood_spec` 被否**：run4 没有替换读法的注释或逻辑，它的区间检查意图正确，只是不完整——不满足 R13 对 `misunderstood_spec` 的取证要求（须有主动替代读法）。
- v1.6 规则 R13 的判据顺序在本批首次实战：P025–P027/P029（规则写明 + 产物注释写出替代读法）→ `misunderstood_spec`；P028（规则未写 + 无分支）→ `underspecified_requirement`；P030（写明规则的边界绕过 + 未写规则）→ 并集。

### R16 `trigger_condition`：P028、P030

- B 的意见：参数（容量）本身非法 → `malformed_input`。
- **裁决：维持 A 的 `composed_features`。**
- 依据：这两条故障**不是**单看参数就能判定的——同一个容量值（例如 16）在未暂存任何字节时完全合法，只有**先前的 PUSH 留下 32 字节状态**之后才成为非法。即故障需要"先前调用留下的状态 × 后续调用的参数"相互作用才出现 → v1.6 R16 的 `composed_features`。`malformed_input` 保留给"参数本身在任何状态下都非法"（如 P025–P027/P029 的越界指针）。

### R8 `runtime_manifestation`：P025/P026/P027/P029

- B 的意见：非法指针区间被当成合法区间继续执行，没有任何错误信号 → 加 `silent_error`。
- **裁决：采纳 B，改为 `wrong_output;silent_error`。**
- 依据：与 T2 的 P015–P022（非法优先级被静默接受）**同型**——非法输入被当成合法值继续，调用表面成功、无错误通道。两条标签都有直接证据（返回值为错 = `wrong_output`；无错误信号、调用成功 = `silent_error`），按 R8/R5 的并集口径采纳，并保持与 T2 已裁决口径一致。

### R1 `technical_mechanism`：P030

- B 的意见：产物隐含假设"容量 ≥ 0 就是合法域"→ 加 `incorrect_assumption`。
- **裁决：维持 A 的 `missing_error_handling`。**
- 依据：R1 把 `incorrect_assumption` 限定在"输入被**静默归一化**成合法值后继续"（有假设性变换）；本产物的 `SYS_LIMIT` 是把参数**原样存下**，既没有变换也没有夹取，缺的是一个校验分支 → 落在 R1 的 `missing_error_handling` 一侧（"缺失错误分支且不存在假设性变换，如未检查返回值"）。对照 T2 的优先级夹取（确实做了 `if (p < MIN) p = MIN` 的变换）才标 `incorrect_assumption`。

## 4. 对 `cases.csv` 的修改

共 6 行（每行在 `coder_notes` 追加裁决说明）：

| case | 字段 | 由 | 改为 | 规则 |
|---|---|---|---|---|
| P025, P026, P027, P029 | runtime_manifestation | wrong_output | wrong_output;silent_error | R8 |
| P028 | generation_root_cause | missing_corner_case | underspecified_requirement | R13 |
| P030 | generation_root_cause | missing_corner_case | missing_corner_case;underspecified_requirement | R13 |

未改动：P028/P030 的 `trigger_condition` 维持 `composed_features`（R16）；P030 的机制维持 `missing_error_handling`（R1）。

## 5. 遗留与限制

- 裁决后仍不一致：`trigger_condition` 4/6（P028/P030 的 `composed_features` vs `malformed_input`）、`technical_mechanism` 5/6（P030 的并集 vs 单选）、`generation_root_cause` 5/6（P030 的并集与 B 的并集只差 `misunderstood_spec` 一项）。三项都是**定义边界**分歧，已分别写进 v1.6 的 R16 / R1 与 R13。
- 编码者 B（deepseek-v4-pro）不是人类编码者；正式论文仍需真人第二编码者按 codebook v1.6 复核。
- 独立于双编码：主控复跑发现 T3 的 5/5 产物**接受**零长度（`run_log.md`/`CALIBRATION.md` 记为"拒绝"），零长度因此仍不计故障，但**薄头文件与产物已不一致**，后续复跑会看到 5/5 在该规则上失败——论文方法部分需说明（已记入该套件 `run_log.md` 的"主控独立复跑记录"）。
