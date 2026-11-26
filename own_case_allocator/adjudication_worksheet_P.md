# 裁决工作表：P001–P014 双编码分歧（2026-10-14）

## 1. 背景与原则

- 编码者 A：`cases.csv`；编码者 B：`cases_coderB.csv`（独立上下文，仅依据 `second_coder_package_P.md` 原始证据 + codebook v1.1）。
- 分歧规模：`technical_mechanism` 10 条、`generation_root_cause` 12 条、`runtime_manifestation` 1 条、`test_escape_reason` 4 条、`repair_type` 1 条。
- 原则：以 codebook 既有定义为准；定义不足时补充规则（写入 codebook v1.4）并记录；裁决须能解释"B 为何可辩"，不得简单以多数或权威定案。

## 2. 逐类裁决与规则

### R1 `technical_mechanism`：`incorrect_assumption` vs `missing_error_handling`（P001, P002, P003, P004, P006, P007, P009, P012, P014）

- B 的意见：这些实现缺错误分支，应标 `missing_error_handling`。
- **裁决：维持 A 的 `incorrect_assumption`。**
- 依据：codebook v1.1 对 `incorrect_assumption` 的定义明确包含"对输入……或状态做出了错误假设"。这些实现并非"漏掉一个检查"，而是主动把非法输入**归一化**成合法值后继续执行（`size == 0 → 1/MINP`、`alignment <= 8 → 8`、`alignment <= 16 → 走普通分配`），即基于"输入可被修正"的错误假设继续。E 系列中同类条目（E022、E023，`wrong_output` + `malformed_input`）同样标 `incorrect_assumption`，保持语料一致。
- v1.4 规则 R1：输入被**静默归一化**为合法值 → `incorrect_assumption`；`missing_error_handling` 仅用于缺失错误分支且不存在假设性变换（如未检查返回值/NULL、错误路径返回成功）的情形。

### R2 `technical_mechanism`：P013 `incorrect_assumption` vs `out_of_bounds_access`

- **裁决：维持 `incorrect_assumption`。**
- 依据：P013 的实测表现是向后合并被静默跳过（`free_and_coalesce` 失败），该条没有崩溃、没有 sanitizer 报告，即**没有观察到越界访问**；误差来源是"footer 的值等于块大小"这一对自身元数据**状态**的错误假设（定义含"状态"）。同一根因在 P011 上确实产生了越界访问（确定性崩溃 + UBSan 错位访问），因此 P011 标 `out_of_bounds_access`，两条按各自证据分别标注。
- v1.4 规则 R2：`out_of_bounds_access` 只在有实际越界访问证据（崩溃栈、sanitizer 报告、越界观测）时使用；同一根因在不同案例按各自证据分别标注。

### R3 `generation_root_cause`：`misunderstood_spec` 过宽与五值边界（12 条）

裁决采纳 B 的分层（理由：能区分"规则根本没写"、"写了但被顺序/短路绕过"、"必须两个特性交互才触发"、"修复不彻底"）：

| case | 编码者 A | 编码者 B | 裁决 | 规则 |
|---|---|---|---|---|
| P001 | misunderstood_spec | missing_corner_case | **missing_corner_case** | R3c |
| P002 / P003 / P004 / P006 / P007 / P009 | misunderstood_spec | underspecified_requirement | **underspecified_requirement** | R3a |
| P005 / P010 / P011 | missing_corner_case | feature_isolation | **feature_isolation** | R3b |
| P012 | misunderstood_spec | missing_corner_case | **missing_corner_case** | R3c |
| P008, P013 | missing_corner_case | missing_corner_case | 一致 | — |
| P014 | underspecified_requirement | shallow_repair | **shallow_repair** | R3d |

即 A 把 `misunderstood_spec` 用得过宽（10 条）；薄 prompt 条件下该值实际不适用，因为规格根本没写这些规则。

v1.4 规则 R3：

- **R3a `underspecified_requirement`**：契约/需求未给出该规则，生成物也没有对应分支。注意：本实验为薄 prompt 条件，规则留白是**实验设计**，须在 `coder_notes` 注明，避免被读作对真实世界规格质量的普遍判断。
- **R3b `feature_isolation`**：单特性局部正确，必须两个特性交互（如对齐分配 + 后续释放/合并元数据）才失败。
- **R3c `missing_corner_case`**：写了相关校验，但被顺序、短路或边界条件绕过（"写了但没生效"）。
- **R3d `shallow_repair`**：修复轮/迭代中修掉了被报告的故障，但同类兄弟分支未处理。
- 澄清：`misunderstood_spec` 仅用于"规格写明而生成物理解错"的情形；本批 P 系列没有案例满足该条件，故该值在本批为 0——这本身是薄 prompt 条件的一个可报告特征。

### R4 `runtime_manifestation`：P011（`crash;data_corruption` vs `crash`）

- **裁决：采纳 B，改为 `crash`。**
- 依据：P011 的 201/201 条序列全部在 `aligned_lifecycle` 崩溃，未观察到内容损坏消息。codebook 要求只标证据直接支持的表现；`data_corruption` 仅保留在 P005、P010（两条都实际出现过 `live block content corrupted`）。

### R5 `test_escape_reason`：增补型分歧（P005, P010, P011, P008）

- **裁决：P005/P010/P011 维持 A 的双标签（`visible_tests_too_narrow` + `no_hidden_composition_test`）；P008 采纳 B，增加 `test_oracle_too_weak`。**
- 依据：可见套件既是"过窄"（happy path）又"没有组合测试"，两条件都成立时取并集。P008 的可见 realloc 测试只验证增长与 1 个字节、不验证后续可用性，oracle 本身过弱，证据支持增加该标签。
- v1.4 规则 R5：逃逸原因层允许多标签并集；报告一致性时区分"增补型"（一方的标签集是另一方的子集）与"替换型"（互相冲突）分歧。

### R6 `repair_type`：P014（`no_fix` vs `partial_fix`）

- **裁决：采纳 B，改为 `partial_fix`。**
- 依据：codebook 4.9：`partial_fix` = "修复一个故障，但另一个故障仍存在"。修复轮确实消除了被报告的失败（其余 6 项 201/201 通过），但保留了 `aligned_alloc(·, 0)` 的同类缺口。

## 3. 对 `cases.csv` 的修改

共 10 行改动（每行在 `coder_notes` 追加裁决说明）：

| case | 字段 | 由 | 改为 |
|---|---|---|---|
| P001 | generation_root_cause | misunderstood_spec | missing_corner_case |
| P002, P003, P004, P006, P007, P009 | generation_root_cause | misunderstood_spec | underspecified_requirement |
| P005, P010, P011 | generation_root_cause | missing_corner_case | feature_isolation |
| P011 | runtime_manifestation | crash;data_corruption | crash |
| P012 | generation_root_cause | misunderstood_spec | missing_corner_case |
| P008 | test_escape_reason | visible_tests_too_narrow | visible_tests_too_narrow;test_oracle_too_weak |
| P014 | generation_root_cause | underspecified_requirement | shallow_repair |
| P014 | repair_type | no_fix | partial_fix |

（P013 无需改动：根因 `missing_corner_case` 与机制 `incorrect_assumption` 经 R1/R2 复核均成立。）

## 4. 遗留与限制

- `technical_mechanism` 是本批唯一未收敛的字段（裁决后仍 4/14）。原因是 codebook 未预先写死边界，而非证据差异（双方事实描述一致）。规则已写入 v1.4，但 B 的表按旧规则编码、保留作独立性记录，不追溯修改；论文应报告"裁决前 kappa + 裁决规则 + 裁决后一致率"。
- 编码者 B（二次编码）的实际模型 = 派发时的会话模型，本批为 glm-5.3-flash（`Agent` 子代理跑在会话模型上，无法指定模型）；属**同模型**内部二次标注。编码者 A（一次编码）的模型未单独存档（表内 `model_name` 记的是生成产物的模型）。两者均非人类编码者；正式论文仍需真人第二编码者。
- B 只看到 A 摘选的证据档案，存在证据选择偏差；后续可对少数案例提供完整产物与工具链重测一致性。
- 规则 R3a 依赖"薄 prompt 留白"这一实验事实，未来若做 C2（CORE-harness 条件）实验，同一现象应改标为 `misunderstood_spec` 或 `missing_corner_case`（取决于当时的契约是否给出该规则）。
