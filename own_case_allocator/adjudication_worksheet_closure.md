# 裁决工作表：P037–P040 双编码分歧（收口批，2026-10-16）

## 1. 背景与原则

- 编码者 A：`cases.csv`（四条的一次编码，跨 glm-5.3-flash / deepseek-flash 两个批次）；编码者 B：`cases_coderB_closure.csv`（**deepseek-v4-pro**，`CreateWorkflow` 的 `subagent_model` 显式指定；独立上下文，仅依据 `second_coder_package_closure.md` 与 codebook v1.6；交回时已声明未读禁读文件）。
- 分歧（裁决前）：`runtime_manifestation` 2/4、`generation_root_cause` 2/4、`trigger_condition` 3/4；其余 8 个字段全 1.000——**`technical_mechanism` 4/4 一致**，四个人工新机制取值（`missing_error_handling`、`lock_order_inversion`、`use_after_free`、`missing_memory_barrier`）都得到独立确认。
- 原则、分类口径同前（替换型按规则定案、增补型优先并集、规则不足则补进 codebook）。

## 2. 分歧分类

| 字段 | 案例 | A | B | 类型 | 裁决 |
|---|---|---|---|---|---|
| `generation_root_cause` | P037 | `missing_corner_case` | `underspecified_requirement` | 替换型 | **采纳 B** |
| `generation_root_cause` | P038 | `misunderstood_spec` | `missing_corner_case` | 替换型 | **采纳 B** |
| `trigger_condition` | P037 | `malformed_input` | `composed_features` | 替换型 | 维持 A |
| `runtime_manifestation` | P039 | `data_corruption;security_violation` | 加 `wrong_output` | 增补型 | 维持 A |
| `runtime_manifestation` | P040 | `wrong_output;silent_error` | 减 `silent_error` | 缩窄型 | 维持 A |

## 3. 逐类裁决与规则

### R13 `generation_root_cause`：P037、P038（两条都采纳 B）

- **P037 采纳 `underspecified_requirement`。** 该产物的 `cd_submit` **完全没有** NULL 处理分支——既没有拒绝、也没有防护调用。按 R13 的判据顺序，第一问"规则写进 agent 可见处没有"：`fn == NULL → -1` 这条**只在 oracle**（薄头文件只用 `-1` 说明"请求表满"），第二问才是"替换还是绕过"——这里**根本没有可被绕过的检查**，所以 `missing_corner_case`（要求"写了却被短路/早退/边界绕过"）不成立。A 的 `coder_notes` 自己也承认这是 convention gap，却按"崩溃是一种缺失的角落"归到 `missing_corner_case`——那是把"代码不安全"与"写明的规则被绕过"混为一谈。R13 补齐后 B 的归属更准。
- **P038 采纳 `missing_corner_case`。** 条件变量语义（signal 把等待最久者移到其锁队列**队首**、若锁空闲立即取得所有权、broadcast 对每个等待者做同一件事）**都写在薄头文件**里；该产物**确实写了**"移到锁队首"的逻辑（`q_push_front`），失败点是它调用的 `lock_grant` 在锁仍被持有时**提前 `return`**，于是移交从未发生。这与 **P031（同一产物的 broadcast 案例）完全同形**——那条 A 判的就是 `missing_corner_case`；A 在本条判 `misunderstood_spec` 与自己的 P031 裁决不自洽（产物没有任何替代读法的注释或逻辑）。按 R13 第二问，是"写了却被短路" → `missing_corner_case`。

### R16 `trigger_condition`：P037（维持 A）

- B 的意见：触发需要 `cd_submit` 与 `cd_flush` 两步协作 → `composed_features`。
- **裁决：维持 A 的 `malformed_input`。** 依据 R16 的第二句："单个调用的参数本身非法即可触发 → `malformed_input`"。NULL 回调**在任何状态下都非法**（oracle 第 7 条要求拒绝它），不是"某个值在特定状态下才成为非法"（那才是 P028/P030 与 P039 那种 `composed_features`）。暴露故障确实还要走一次 flush，但 flush 是 API 的**正常流程**、不是"两个特性相互作用"；把正常流程也算组合会把 `composed_features` 泛化到几乎所有前置调用即失败的案例。
- 为此给 R16 补一条判据（写入 codebook）：**参数在任何状态下都非法 → `malformed_input`；参数只在"先前调用留下的状态"下才非法 → `composed_features`。**

### R8 `runtime_manifestation`：P039（维持 A）

- B 的意见：复现第 5 步 `cap_read` 返回 4（而不是 `-CAP_EINVAL`）、第 8 步 `cap_rights` 返回 3（而不是 -1），是"返回值错" → 加 `wrong_output`。
- **裁决：维持 A 的 `data_corruption;security_violation`。** 这两条标签已经覆盖了同一观测的两个侧面（跨主体读到并**写穿**了属主的新 blob = 内容损坏；非授权主体访问 = 安全违规）。`wrong_output` 描述的是**同一个事实的第三种说法**（该失败的调用成功了），加进去只是稀释机制特异的类别。这与 T1 的先例一致：P005/P010 的直接观测是"崩溃 + 内容损坏"，A 标 `crash;data_corruption`，没有加 `wrong_output`。R8 的并集口径只用于"并集带来新信息"的情形（如 T2/T3 的 `silent_error`），不用于同义复述。

### R8 `runtime_manifestation`：P040（维持 A）

- B 的意见：只应标 `wrong_output`（API 返回成功但结果错），去掉 `silent_error`。
- **裁决：维持 A 的 `wrong_output;silent_error`。** 判据同 T2/T4：`silent_error` 用于"把非法状态改成**表面合法值**"——该产物把 layer 自己的每槽记录当作占用的权威、把机器的共享字当作"镜像"（其设计摘要原话），于是取走消息后机器就绪字仍是 3、**没有任何错误信号**。这是"表面合法"的直接证据；只标 `wrong_output` 会丢掉"状态的合法性被伪造"这一半。

## 4. 对 `cases.csv` 的修改

共 2 行（`coder_notes` 追加裁决说明）：

| case | 字段 | 由 | 改为 | 规则 |
|---|---|---|---|---|
| P037 | generation_root_cause | missing_corner_case | underspecified_requirement | R13 |
| P038 | generation_root_cause | misunderstood_spec | missing_corner_case | R13 |

P039、P040 不改（R8 复核成立）；P037 的 `trigger_condition` 不改（R16）。
另：把 **P038 行并入 `cases_coderB_kernel.csv`**，使 T4 的 B 表覆盖 **P031–P038（7 条）**。

## 5. 遗留与限制

- 裁决后仍未收敛：`runtime_manifestation` 2/4（P039 的 `wrong_output`、P040 的 `silent_error`，前者是**增补型**、后者是**缩窄型**，均非事实冲突）、`trigger_condition` 3/4（P037）。两者都已在 R8/R16 里写明判据。
- **`technical_mechanism` 4/4 一致**值得记录：本批四个机制取值横跨四个任务与三个批次，两轮编码者独立给出同一取值，说明机制层（尤其 v1.6 的 R15 与 v1.5 的 R9 写死边界之后）是本项目里最稳的一层。
- 编码者 B（deepseek-v4-pro）不是人类编码者；正式论文仍需真人第二编码者按 codebook v1.6 复核 P001–P040。
