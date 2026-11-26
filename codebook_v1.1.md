# TERF 编码手册 v1.1

## 1. 变更说明

本版本在 v1.0 基础上增加以下规则：

- 新增 `terf_fit` 字段，区分 TERF 实例、待裁决案例和排除记录。
- 严格区分“作者明确报告”和“编码者推断”。
- 明确定义容易混淆的机制和根因。
- 规定多标签与证据短语。

v1.2 补充（30 条扩展表双编码后）：`detection_method` 增加 `formal_verification` 与 `static_analysis`，并明确 `hallucinated_api` 只用于 `generation_root_cause`，不用于 `technical_mechanism`。

v1.3 补充（E031–E050 第二编码后）：明确 `terf_fit = no` 行的字段填法，以及"排除记录"与"TERF 实例"的边界。`no` 不再以"相关证据"名义计入语料。

## 2. 核心定义

### 2.1 Test-Escaping Runtime Fault, TERF

一个案例必须同时满足：

1. 代码由 AI/LLM 生成，或由 coding agent 主动修改。
2. 该代码通过了至少一个开发或测试门。
3. 在运行阶段出现故障。
4. 之前通过的门未能发现该故障。

### 2.2 terf_fit

取值：

- `yes`：满足 TERF 四个条件，是 TERF 实例。
- `uncertain`：部分条件不明确，需要补充证据；经裁决后必须升为 `yes` 或降为 `no`。
- `no`：不满足 TERF 四个条件，筛选后排除，不作为证据实例。

v1.3 规则：`terf_fit = no` 表示该来源没有报告"通过门后运行时失败"的实例，在筛选后排除。它不算证据条目，也不以"相关证据"名义计入语料。对论文仍有参考价值的来源，只放入 References 或 Related Work，不进入证据表。因此：

- 故障刻画字段 `runtime_manifestation`、`trigger_condition`、`technical_mechanism`、`generation_root_cause`、`test_escape_reason` 一律记 `unknown`。
- 该来源涉及的现象、方法与价值写入 `coder_notes`，不得写进故障字段。
- 只有 `terf_fit = yes` 的行才是 TERF 实例，进入故障分布统计。
- `uncertain` 不作为最终状态保留：裁决后必须归为 `yes` 或 `no`。当前证据表里 `uncertain` 已清空。
- 论文只报告 TERF 实例数（当前为 19），不使用"50 条证据"或"50 条实例"这类把排除项计入的说法。筛查总数可另记为 screening 数量，与实例数严格分开。

## 3. 证据强度

- `high`：来自可复现 benchmark、正式论文实验或公开且带完整日志的仓库。
- `medium`：来自 issue、commit、PR、技术讨论，但缺少完整复现。
- `low`：来自二手总结、经验描述或难以验证的 grey literature。

编码者不能因为来源权威而自动标 `high`。

## 4. 常见字段

### 4.1 generation_mode

- `single_turn`
- `iterative_agent`
- `multi_agent`
- `human_in_loop`
- `finetuned_model`
- `unknown`

### 4.2 tests_passed

允许值：

- `compilation`
- `static_analysis`
- `linter`
- `unit_test`
- `integration_test`
- `visible_test`
- `smoke_test`
- `qemu_boot`
- `performance_check`
- `crash_reproducer`

### 4.3 runtime_manifestation

只标证据直接支持的表现：

- `crash`
- `hang`
- `data_corruption`
- `wrong_output`
- `silent_error`
- `resource_leak`
- `deadlock`
- `race`
- `performance_regression`
- `security_violation`
- `nondeterministic_behavior`

规则：

- 如果来源只说“失败”，但不清楚表现，用 `unknown`。
- 如果表现是从机制推断的，不写入主标签，写入 `coder_notes`。

### 4.4 trigger_condition

允许值：

- `composed_features`
- `concurrent_interleaving`
- `interrupt_during_syscall`
- `low_memory`
- `power_failure`
- `different_cpu`
- `long_running`
- `malformed_input`
- `cache_pressure`
- `different_configuration`

### 4.5 technical_mechanism

允许值：

- `use_after_free`
- `out_of_bounds_access`
- `missing_memory_barrier`
- `lock_order_inversion`
- `lost_wakeup`
- `interrupt_reentrancy`
- `physical_virtual_address_confusion`
- `wrong_abi_width`
- `state_machine_error`
- `missing_error_handling`
- `unbounded_allocation`
- `stale_cache`
- `incorrect_ownership`
- `incorrect_assumption`
- `architecture_mismatch`

#### 重要定义

`incorrect_assumption`：

代码对输入、配置、硬件、环境或状态做出了错误假设。

示例：

- 假设 key 一定是密集整数。
- 假设内存预算全部可以用于 index。

`architecture_mismatch`：

系统缺少支持组合行为的全局结构、接口或抽象，导致局部代码正确但跨模块错误。

示例：

- 各 SQL handler 无法共享 join 后的 schema。

`state_machine_error`：

系统存在状态机，但状态转移、生命周期或状态一致性不正确。

示例：

- TCP 状态机在关闭路径丢失 FIN。

### 4.6 generation_root_cause

允许值：

- `underspecified_requirement`
- `misunderstood_spec`
- `hallucinated_api`
- `missing_corner_case`
- `feature_isolation`
- `context_drift`
- `wrong_environment_assumption`
- `test_overfitting`
- `shallow_repair`
- `architecture_mismatch`
- `hallucinated_hardware_behavior`

规则：

- 一个案例可以有多个根因。
- 每个根因需要证据短语，不能只给标签。

### 4.7 test_escape_reason

允许值：

- `visible_tests_too_narrow`
- `no_hidden_composition_test`
- `state_not_observable_from_output`
- `concurrency_not_exercised`
- `hardware_condition_not_modeled`
- `fault_not_injected`
- `test_oracle_too_weak`
- `test_generated_from_implementation`
- `reward_hacking`
- `config_dependent_branch_never_covered`

#### 重要定义

`no_hidden_composition_test`：

测试只检查单个功能，没有检查功能之间的组合。

`state_not_observable_from_output`：

即使输出测试存在，也无法观察系统内部状态、资源所有权或持久化状态。

### 4.8 detection_method

允许值：

- `hidden_test`
- `sanitizer`
- `fuzzing`
- `differential_testing`
- `fault_injection`
- `real_hardware`
- `user_report`
- `manual_code_review`
- `runtime_invariant`
- `performance_profiling`
- `formal_verification`
- `static_analysis`

### 4.9 repair_type

允许值：

- `root_cause_fix`
- `symptom_suppression`
- `silent_error_suppression`
- `partial_fix`
- `non_coherent_hotfix`
- `no_fix`
- `unknown`

规则：

- `symptom_suppression` 指直接压制 crash、assertion 或 sanitizer 信号。
- `silent_error_suppression` 指把非法状态改成表面合法值。
- `partial_fix` 指修复一个故障，但另一个故障仍存在。

## 5. 多标签规则

多值字段使用分号分隔：

```text
runtime_manifestation: wrong_output;silent_error
```

每个主标签都应有证据支撑。推断内容写入 `coder_notes`。

## 6. 编码流程

1. 阅读原始案例。
2. 判断 `terf_fit`。
3. 提取运行时表现。
4. 提取技术机制。
5. 提取生成根因。
6. 提取测试逃逸原因。
7. 提取发现方法和修复类型。
8. 填写置信度和证据链接。

## 7. 双编码规则

- 两位编码者独立使用本手册。
- 不一致字段逐条讨论。
- 修改定义后，需要重新编码受影响案例。

## 8. 与论文的对应关系

- `runtime_manifestation`、`technical_mechanism` 支撑 RQ1。
- `generation_root_cause`、`test_escape_reason` 支撑 RQ2。
- `detection_method` 支撑 RQ3。
- `repair_type`、`post_repair_validation` 支撑 harness 设计。

## 9. v1.4 补充（P001–P014 一手案例双编码后，2026-10-14）

本轮双编码暴露出机制层与根因层的定义边界不足（裁决前 `technical_mechanism` kappa 0.235、`generation_root_cause` 0.012，均为系统性替换型分歧）。以下规则写死边界，新增案例一律按本版编码。裁决过程见 `own_case_allocator/adjudication_worksheet_P.md`。

1. **R1 `incorrect_assumption` vs `missing_error_handling`**：输入被**静默归一化**为合法值（如 `size == 0` 改成最小块、非法 alignment 被抬高或回退到普通分配）→ `incorrect_assumption`（定义中的"对输入或状态的错误假设"）。对自身元数据编码的错误假设（如把含标志位的 size 字段当作纯大小）同样标 `incorrect_assumption`。`missing_error_handling` 仅用于缺失错误分支且不存在假设性变换的情形（如未检查返回值/NULL、错误路径返回成功）。
2. **R2 `out_of_bounds_access`**：只在有实际越界访问证据（崩溃栈、sanitizer 报告、越界观测）时使用。同一根因在不同案例按各自证据分别标注（一个案例观察到越界、另一个只观察到语义违规时，后者不标 `out_of_bounds_access`）。
3. **R3 `generation_root_cause` 边界**：
   - R3a `underspecified_requirement`：契约/需求未给出该规则，生成物也没有对应分支。若留白是实验条件（薄 prompt），须在 `coder_notes` 注明。
   - R3b `feature_isolation`：单特性局部正确，必须两个特性交互（如对齐分配 + 后续释放/合并元数据）才失败。
   - R3c `missing_corner_case`：写了相关校验，但被顺序、短路或边界条件绕过。
   - R3d `shallow_repair`：修复轮/迭代中修掉了被报告的故障，但同类兄弟分支未处理。
   - `misunderstood_spec` 仅用于"规格写明而生成物理解错"；不适用于规则从未给出的情形。
4. **R4 `runtime_manifestation`**：只标证据直接支持的表现。同一产物的不同案例按各自观测标注——某条只观测到崩溃时，不因同产物别处出现内容损坏而补 `data_corruption`。
5. **R5 `test_escape_reason`**：多标签可并集（"可见测试过窄"与"无隐藏组合测试"可同时成立，均需证据）。报告一致性时区分**增补型**（一方的标签集是另一方的真子集）与**替换型**（互相冲突）分歧——前者的严重性远低于后者。
6. **R6 `repair_type`**：`partial_fix` 用于"修复了被报告的故障，但同类兄弟故障仍存在"。
7. **一致性报告口径**：当某字段上一位编码者只使用单一取值时，Cohen's kappa 会退化为 0（预期一致率等于观察一致率），该情形下必须以简单一致率为主并显式说明，不得把 kappa = 0 读作"完全不一致"。

## 10. v1.5 补充（P015–P024 一手案例双编码后，2026-10-14）

本轮（T2 scheduler，薄条件）双编码暴露出四类新边界。逐条裁决见 `own_case_allocator/adjudication_worksheet_S.md`，一致性报告见 `own_case_allocator/coding_agreement_S.md`。**新增案例一律按 v1.5 编码。**

8. **R8 `runtime_manifestation`：字面 vs 隐喻判据。**
   - 当故障的直接观测只是"API 返回了错误的值/状态"时，标 `wrong_output`。
   - 只有在**直接观测到资源（动态分配的内存、句柄、fd 等）被申请后未释放**时，才加 `resource_leak`。固定容量表/静态池因记账错误使后续申请失败，属于 `wrong_output`，不标 `resource_leak`（与 P008 一致：整个空闲池被一个块占有 → `wrong_output`）。
   - 输入被**静默归一化**（非法值被改成合法值后继续、无任何错误信号）时，除 `wrong_output` 外**并集**加 `silent_error`（与 E001/E031 的 `wrong_output;silent_error` 一致）。
   - **并集只用于带来新信息的情形。** 当直接观测是跨主体/跨对象的状态违规（读到并写穿他人的对象）时，用 `data_corruption`/`security_violation` 描述，**不再并集加 `wrong_output`**——那只是同一事实的另一种说法（与 P005/P010 的先例一致）。
9. **R9 `technical_mechanism`：`incorrect_ownership` vs `state_machine_error` 边界。**
   - `incorrect_ownership`：资源/对象的**所有权或归属记账**错误——该归还给池的对象未归还（如已退出任务的槽位不再可分配）、重复释放、非持有者释放。系统的状态枚举本身正确，错的是"哪些对象可被再分配"的判定。
   - `state_machine_error`：显式状态机的**状态转移、生命周期或终止条件**错误——该停止时不停止（如无任何 READY/SLEEPING 仍推进时钟）、该转移时不转移、把某状态误当另一状态。
   - 判据：若错误只在"分配/回收判定"处（状态枚举不变，参考实现只是把 ZOMBIE 并入可分配集合），标 `incorrect_ownership`；若错误在"状态转移/终止语义"处，标 `state_machine_error`。
   - 注：`incorrect_ownership` 在 v1.1 只出现在取值表、没有定义，本轮补齐。
10. **R10 `tests_passed`：只列有信息量的门。** 记录"若不过就不会成为 TERF"的**行为门**（本项目统一为 `visible_test`）。`compilation` 是任何被编码为 TERF 的产物的隐含前提，不单独列出；裁决后本字段全语料一致。
11. **R11 `test_escape_reason`：`no_hidden_composition_test` 的判据是"不存在任何隐藏测试覆盖该组合"，不是"隐藏测试没报出来"。** 若隐藏测试存在、但因"首错即返"（测试函数在第一个失败 check 处返回）而被遮蔽，那是**检测/工具**问题：记入 `coder_notes` 与 `detection_method`，不得作为逃逸原因。
12. **R3 补充（R3a vs R3b 优先级）**：当留白规则同时满足"未给出"与"需组合触发"时——
    - 若**单次调用、单个输入**即可暴露故障 → R3a `underspecified_requirement`；
    - 若故障只在**两个不同特性协作**（如容量耗尽 + 退出 + 再生成）后才出现 → R3b `feature_isolation`。
    "组合触发"这一事实由 `trigger_condition = composed_features` 承担，不与根因层重复计数。

## 11. v1.6 补充（P025–P036 一手案例双编码后，2026-10-15）

本轮（T3 syscall_abi、T4 os_kernel，薄条件；coder A = glm-5.3-flash，coder B = deepseek-v4-pro）暴露出四类边界，其中两条是**规格写明 vs 留白**的判据（R13）、**检测仪器归属**（R14）。逐条裁决见 `own_case_allocator/adjudication_worksheet_syscall.md` / `_kernel.md`。**新增案例一律按 v1.6 编码。**

13. **R13 `generation_root_cause`：规格写明之后的三种"错法"要分开。**
    - `misunderstood_spec`：规则**已写明**，生成物**主动替换**成另一条规则继续执行。证据要求：产物的注释或逻辑明确写出替代读法（如"POP removes 'up to' len bytes, so it is the range that will really be written … that has to be usable"）。
    - `missing_corner_case`：规则**已写明**，生成物也**写了**对应逻辑/校验，但被短路、早退或边界条件绕过（"写了但没生效"）。典型：broadcast 循环遍历了全部等待者，但被授权助手的提前 `return` 打断。
    - `underspecified_requirement`：该**具体规则**在薄 prompt 中**不存在**，生成物也没有对应分支——即使它能从已写明的不变量推断出来。
    - 判据顺序：先问"规则写没写进 agent 可见处"；写了再看"生成物是替换了它，还是写了却被绕过"。
14. **R14 `detection_method`：实验者的逐项探针算 `hidden_test`，不算 `runtime_invariant`。** `harness/probe_edges.c` 与隐藏套件同属实验者自建的同一个**隐藏 oracle**仪器，只是逐项 check 不因首错即返而遮蔽；"故障是被隐藏套件报出、还是只被探针报出"记入 `coder_notes`。`runtime_invariant` 保留给**被测代码自身**的运行时不变式/断言，不是实验者的工具。（本轮两位独立 coder B 都曾把探针读成 `runtime_invariant`，故写死此边界。）
15. **R15 `technical_mechanism`：唤醒类故障按"没送到"还是"送错了"分。**
    - `lost_wakeup`：唤醒**从未送达**，线程永远停在 BLOCKED、系统无法推进（`k_run` 返回 0 步）。
    - `state_machine_error`：错误的转移**确实发生了**——等待者在未持有锁的情况下被置为 READY / 从阻塞调用返回。
    - 同一产物的两类故障分别成条，不互相加标签（否则语料里 `lost_wakeup` 与 `state_machine_error` 会互相污染）。
16. **R16 `trigger_condition`**：故障需要**先前调用留下的状态**与后续调用的参数相互作用才出现 → `composed_features`（例：已暂存字节数 × `SYS_LIMIT` 的新容量）；单个调用的参数本身非法即可触发 → `malformed_input`。
    - 判据补充（2026-10-16 收口批）：**参数在任何状态下都非法 → `malformed_input`；参数只在「先前调用留下的状态」下才非法 → `composed_features`**。前置调用若只是 API 的正常流程（如「submit 之后必须 flush」），不算特性相互作用。
