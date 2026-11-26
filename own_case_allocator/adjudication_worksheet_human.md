# 真人编码 vs AI 编码：一致率与裁决表

日期：2026-10-31。真人表：`own_case_allocator/cases_human_coded.csv`（原填写文件
`human_coding_table.csv`）。AI 表：`own_case_allocator/cases.csv`。**在裁决前不修改 `cases.csv`。**

## 1. 一致率

| 层 | 完全一致 | Jaccard 均值 | Cohen's kappa（按标签宏平均） | 备注 |
|---|---|---|---|---|
| runtime_manifestation | 24/43 | 0.742 | 0.531 | 真人常去掉 `silent_error` |
| trigger_condition | 39/43 | 0.942 | 0.604 | 4 处分歧 |
| technical_mechanism | 20/43 | 0.477 | **0.266** | 系统性：真人用更宽的标签 |
| generation_root_cause | 11/43 | 0.291 | **0.052** | 几乎无一致性；真人 27 次填 `missing_corner_case` |
| test_escape_reason | 37/43 | 0.907 | 0.000* | *几乎全是 `visible_tests_too_narrow`，kappa 退化；看完全一致率 |
| detection_method | 39/43 | 0.953 | -0.000* | *同上，`hidden_test` 占绝对多数 |
| repair_type | 43/43 | 1.000 | 1.000 | baseline 全 `no_fix` |
| **terf_fit** | **43/43** | — | **1.000** | 两人都判全部为 TERF |

* kappa 为 0 不代表完全一致率低，而是标签几乎恒定、kappa 的分母退化；这两层以完全一致率为准。

**结论**：两人对“是不是 TERF”完全一致，对表现层中等一致，对**机制层与根因层一致性很低**。
这不是随机噪声，而是三套系统性口径差异（见 §2）。论文不能直接报“高 human-AI 一致”，
必须先裁决或修订 codebook。

## 2. 系统性模式

### 2.1 根因层（32 处分歧，27 处归到 missing_corner_case）

| 模式 | AI | 真人 | 案例 |
|---|---|---|---|
| RC1 | `underspecified_requirement` | `missing_corner_case` | P002, P003, P004, P006, P007, P009, P015, P017, P019, P022, P024, P028 |
| RC2 | `feature_isolation` | `missing_corner_case` | P005, P010, P011, P016, P018, P020, P021, P023 |
| RC3 | `misunderstood_spec` | `missing_corner_case` | P025, P026, P027, P029, P032, P034, P035 |
| RC4 | `missing_corner_case;underspecified_requirement` | `missing_corner_case` | P030, P041 |

其余逐案：P008（AI `missing_corner_case` → 真人 `misunderstood_spec`）、
P014（AI `shallow_repair` → 真人 `underspecified_requirement`）、
P042（AI `missing_corner_case;misunderstood_spec` → 真人 `misunderstood_spec`）。

### 2.2 机制层（23 处分歧，真人偏好更宽的标签）

| 模式 | AI | 真人 | 案例 |
|---|---|---|---|
| ME1 | `incorrect_assumption` | `missing_error_handling` | P004, P025, P026, P027, P029 |
| ME2 | `incorrect_ownership` | `state_machine_error` | P016, P018, P020, P021, P023 |
| ME3 | `lost_wakeup` | `state_machine_error` | P031, P033, P036 |
| ME4 | `incorrect_assumption` | `state_machine_error` | P013, P043 |
| ME5 | `incorrect_assumption;missing_error_handling` | `missing_error_handling` | P022 |
| ME6 | `lock_order_inversion` | `state_machine_error` | P038 |

其余逐案：P008（`incorrect_ownership` → `missing_error_handling`）、
P011（`out_of_bounds_access` → `incorrect_ownership`）、
P028（`missing_error_handling` → `state_machine_error`）、
P039（`use_after_free` → `incorrect_ownership`）、
P041（`incorrect_assumption;incorrect_ownership` → `out_of_bounds_access`）、
P042（`incorrect_assumption;out_of_bounds_access` → `architecture_mismatch`）。

### 2.3 表现层

| 模式 | AI | 真人 | 案例 |
|---|---|---|---|
| MA1 | `silent_error;wrong_output` | `wrong_output` | P015, P017, P019, P022, P025, P026, P027, P029, P032, P034, P035 |
| MA2 | `hang` | `wrong_output` | P031, P033, P036 |
| MA3 | `crash;data_corruption` | `data_corruption` / `crash` | P005（去 crash）、P010（去 data_corruption） |
| MA4 | 多标签 | 人减少标签 | P041（去 hang/silent/wrong）、P042（加 security）、P043（去 data_corruption） |

### 2.4 触发/逃逸/检测

- P041/P042：AI 有 `malformed_input`，真人只留 `composed_features`。
- P030：AI `composed_features`，真人加 `malformed_input`。
- P040：AI `composed_features`，真人 `concurrent_interleaving`（T7 的可显式重排序）。
- P005/P010/P011：AI 有 `no_hidden_composition_test`，真人只留 `visible_tests_too_narrow`（R11 问题）。
- P008：AI 有 `test_oracle_too_weak`，真人只留 narrow。
- P014：真人用 `config_dependent_branch_never_covered`。
- P040：真人用 `concurrency_not_exercised`。
- P005/P010/P011/P042：AI 有 `sanitizer`，真人只留 `hidden_test`（R14 问题）。

## 3. 模式裁决表（填 decision / rationale）

`decision` 取 `AI` / `HUMAN` / `BOTH` / `OTHER`（OTHER 写建议值）。一个模式的裁决默认适用于
§2 列出的全部案例；有例外写到 §4。

| id | 层 | 模式 | decision | rationale（引用 R3a/R13/R4/R8/R11/R14 等） |
|---|---|---|---|---|
| RC1 | root cause | underspecified → missing_corner | AI | P002/P003/P004/P006/P007/P009/P015/P017/P019/P022/P024 均来自 lean prompt 的规则留白，按 R3a 应保留 `underspecified_requirement`，不能把未提供的规则改称漏角例。 |
| RC2 | root cause | feature_isolation → missing_corner | AI | P005/P010/P011/P016/P018/P020/P021/P023 的失败依赖两个功能或生命周期阶段的交互；按 R3b/R13，跨功能结构缺失属于 `feature_isolation`，不是单一分支漏掉。 |
| RC3 | root cause | misunderstood → missing_corner | AI | P025/P026/P027/P029 与 P032/P034/P035 的契约已写明，代码采用了相反的范围或锁移交语义；按 R13 是误读已给规则，保留 `misunderstood_spec`。 |
| RC4 | root cause | missing_corner+underspecified → missing_corner | BOTH | P030 同时包含未写明的容量下界与可由状态不变量推出的边界，P041 同时有输入检查和生命周期组合缺口；保留 AI 的并集信息，不能一律压成单一漏角例。 |
| ME1 | mechanism | incorrect_assumption → missing_error_handling | AI | P004/P025/P026/P027/P029 的核心是把 API 语义或“全范围有效”错误当成另一种语义，属于具体的错误假设；`missing_error_handling` 会丢失该直接机制。 |
| ME2 | mechanism | incorrect_ownership → state_machine_error | AI | P016/P018/P020/P021/P023 是退出槽位仍被视为占用的资源归属错误；按“具体标签优先”规则，`incorrect_ownership` 比泛化状态机标签更精确。 |
| ME3 | mechanism | lost_wakeup → state_machine_error | AI | P031/P033/P036 的直接机制是广播后等待者没有被唤醒，正是 codebook 定义的 `lost_wakeup`；R13 不应以宽标签替代具体机制。 |
| ME4 | mechanism | incorrect_assumption → state_machine_error | HUMAN | P013 的空闲块合并状态转移和 P043 的撤销遍历状态转移都可由状态不一致直接描述；这些案例没有更具体的机制标签，采用 `state_machine_error`。 |
| ME5 | mechanism | assumption+missing_error → missing_error | BOTH | P022 同时错误地把非法回调/优先级当作可接受输入，并缺少拒绝分支；两种机制均有证据，按多值规则保留 `incorrect_assumption;missing_error_handling`。 |
| ME6 | mechanism | lock_order_inversion → state_machine_error | HUMAN | P038 观测的是条件变量等待队列的计数和 FIFO 状态转移错误，不是两个锁形成环路；`lock_order_inversion` 不符合其定义。 |
| MA1 | manifestation | silent_error+wrong_output → wrong_output | HUMAN | P015/P017/P019/P022/P025/P026/P027/P029/P032/P034/P035 都有直接可见的错误返回、状态或行为；R8 下“可观察返回值错”是 `wrong_output`，不能仅因无崩溃加 `silent_error`。 |
| MA2 | manifestation | hang → wrong_output | AI | P031/P033/P036 的 `k_run` 在仍有阻塞线程时返回 0，系统无法继续推进，属于实际 `hang`；R4 不允许把真实挂死改写为结果错误。 |
| MA3 | manifestation | crash+data_corruption → 单标签 | OTHER (`P005=data_corruption; P010=crash`) | R4/R8 要按实际观测逐案保留：P005 的首要稳定观测是活块内容/元数据损坏，P010 的复现首要观测是崩溃，不能用一个标签覆盖两种表现。 |
| MA4 | manifestation | 多标签 → 减少/增加 | OTHER (`P041=crash;data_corruption; P042=wrong_output; P043=security_violation`) | R4 只保留有独立观测支持的标签，R8 禁止同义重复；按逐案证据收敛，不作统一“全部减少”或“全部增加”。 |
| TR1 | trigger | composed+malformed → composed | HUMAN | P041/P042 的失败需要跨模块或跨阶段组合才能暴露；单个合法/非法参数本身不足以说明全部故障，按 R16 保留 `composed_features`。 |
| TR2 | trigger | composed → composed+malformed（P030） | HUMAN | P030 同时有容量 0 这一单次非法参数和“容量低于已暂存量”这一状态组合；R16 明确支持两个标签并集。 |
| TR3 | trigger | composed → concurrent_interleaving（P040） | HUMAN | P040 的清除写入能否被其他核心观察取决于显式重排序/发布时机，属于 `concurrent_interleaving`；R16 不应把所有跨调用序列都泛化为组合特性。 |
| ES1 | escape | no_hidden_composition → 只 visible（P005/010/011） | AI | 这些案例确实由隐藏套件的组合生命周期路径命中；按 R11，存在并命中的隐藏组合测试时不得删除 `no_hidden_composition_test`。 |
| ES2 | escape | test_oracle_too_weak → 只 visible（P008） | HUMAN | P008 的可见测试只验证一次 realloc 后的单字节保留，未验证后续可分配性；按 R5，`test_oracle_too_weak` 是额外直接原因，不应只保留宽泛的 visible label。 |
| ES3 | escape | visible → config_dependent（P014）/ concurrency_not_exercised（P040） | HUMAN | P014 是修复后才进入的未覆盖 size-zero 分支，P040 的可见测试未施加跨核心发布/重排序；两者分别对应 `config_dependent_branch_never_covered` 与 `concurrency_not_exercised`。 |
| DE1 | detection | hidden+sanitizer → 只 hidden（P005/010/011/042） | AI | ASan/UBSan 对 P005/P010/P011/P042 均提供了命中证据；按 R14，隐藏套件与 sanitizer 都是有效检测方法，不能删除 `sanitizer`。 |

## 4. 逐案例外（填 decision / rationale）

| case | field | AI | 真人 | 证据 | decision | rationale |
|---|---|---|---|---|---|---|
| P008 | generation_root_cause | `missing_corner_case` | `misunderstood_spec` | `repair_stage/results.md`：realloc 吞掉整段空闲区；agent 自述“same root cause” | HUMAN | 修复阶段复现表明首个失败来自 realloc 语义/后续可用性被误解，而不是单纯漏测一个输入；按 R13，已有 API 行为被错误实现应归 `misunderstood_spec`。 |
| P014 | generation_root_cause / escape | `shallow_repair` / `visible_tests_too_narrow` | `underspecified_requirement` / `config_dependent_branch_never_covered` | P014 是 aligned_alloc(size=0) 的契约文本缺口 | HUMAN | 修复 agent 有意不改变未规定的 size-zero 行为，故根因是 `underspecified_requirement`；该分支只在前序 malloc(0) 修复后可达，逃逸为配置/分支未覆盖而非泛化 visible narrow。 |
| P039 | technical_mechanism | `use_after_free` | `incorrect_ownership` | 销毁后槽位复用导致旧句柄复活；use_after_free 是更具体的机制 | AI | 旧句柄在对象销毁后继续解析到复用槽位，符合“释放后使用/复活”的具体机制；按具体标签优先，不用泛化 `incorrect_ownership`。 |
| P040 | trigger / escape | `composed_features` / `visible_tests_too_narrow` | `concurrent_interleaving` / `concurrency_not_exercised` | wm_recv 的 clearing store 未发布；T7 的重排序是显式可施加的 | HUMAN | 首个偏差取决于其他核心何时观察发布状态，属于显式并发交错；可见套件未施加该条件，按 R16/R11 采用两个真人标签。 |
| P042 | technical_mechanism / manifestation | `incorrect_assumption;out_of_bounds_access` / `wrong_output` | `architecture_mismatch` / `security_violation;wrong_output` | 句柄解码不含任务号 + 负下标越界；`architecture_mismatch` 看起来是误读；R4 下没有观测到跨主体数据 | AI | 句柄格式缺少任务身份是 token/ABI 假设错误，非 codebook 所定义的跨模块架构缺口；负下标是额外具体机制。观测到的是错误返回/拒绝语义，未观测到未授权数据读写，故保留 `wrong_output`。 |
| P043 | technical_mechanism / manifestation | `incorrect_assumption` / `data_corruption;security_violation` | `state_machine_error` / `security_violation` | cap_revoke 边扫边失效父链；探针观测 write-through（cap_write=8） | HUMAN | 撤销遍历没有完成传递闭包，是 capability 状态转移错误；探针直接证明撤销后能力仍可读写，支持 `security_violation`，但没有独立的新内容被破坏证据。 |

## 5. 裁决提示

- **根因层**（最关键）：R3a 是“薄 prompt 留白 → `underspecified_requirement`”；R13 是
  “规则写了但被顺序/短路绕过 → `missing_corner_case`”。真人把 27 例都归到 `missing_corner_case`，
  等于把“规则缺失”判成“漏角例”。如果采纳真人，需要为这 27 例逐条说明“规则确实写了”，
  否则应采纳 AI；也可以折中：薄 prompt 缺失规则用 `underspecified_requirement`，实现内部漏分支
  用 `missing_corner_case`，按 case 分。
- **机制层**：codebook 要求机制是“技术故障本身”，不是层名。`lost_wakeup`/`use_after_free`
  比 `state_machine_error` 更具体；如果具体标签成立，优先具体标签（AI 的 ME2/ME3/P039）。
  `incorrect_assumption` vs `missing_error_handling` 取决于故障是“假设错”还是“没处理错误返回”。
- **表现层**：`silent_error` 需要“系统继续运行且没有可观测错误信号”；只是返回值错是
  `wrong_output`。T4 的“hang”是真实挂死（k_run 停住），不是 wrong_output；但如果观测的是
  状态/输出错，可以保留 wrong_output。需要逐案看 `first_divergence_point`。
- **P042 `architecture_mismatch`**：句柄身份是 ABI/令牌设计问题，不是架构不匹配；建议核对该值。
- **R11/R14**：隐藏组合测试/探针存在且命中时，不应去掉 `no_hidden_composition_test`
  或 `sanitizer`；这两处（ES1/DE1）建议按 R11/R14 保留 AI 的标签。

## 6. 填完以后

保存本文件，告诉我“裁决表已填”。主控会：
1. 按模式裁决 + 例外把最终值写回 `cases.csv`（只改被裁决的字段）；
2. 重算 pre/post 一致率（裁决前 = 本表 §1；裁决后 = 与最终语料比较）；
3. 在 `MERGED_ANALYSIS.md` 记录 human-AI 一致率、裁决规则与遗留分歧；
4. 保留 `cases_human_coded.csv` 作为独立编码表，不覆盖。
