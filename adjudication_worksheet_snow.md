# 裁决工作表：snowballing 新增记录（E051–E069）

> 依据：全文核对（2026-10-19）+ 第二编码者（coder B，deepseek-v4-pro）的独立编码 + codebook v1.6。逐条原则见 `coding_agreement_snow.md` 第 3 节。

## 1. `terf_fit`（19/19 一致）

| ID | A | B | 裁决 | 理由 |
|---|---|---|---|---|
| E057 | no | no | **no** | 变异分析注入人工种子故障，不是 AI 产物（条件 1） |
| E065 | no | no | **no** | 任务失败由 benchmark 自己的确定性测试观测到（条件 4） |
| E069 | no | no | **no** | 迁移失败按 diff/准确率判定，无运行期失败证据（条件 3/4） |
| 其余 16 条 | yes | yes | **yes** | 均有"通过门后运行期失败"的全文证据 |

## 2. 采纳 B 的取值

| ID | 字段 | A → B | 理由（全文） |
|---|---|---|---|
| E051 | runtime_manifestation | silent_error → wrong_output;silent_error | 返回普通数值（值错）且无错误信号（静默） |
| E051 | trigger_condition | composed_features → malformed_input | 极端非有限输入；单次调用即可触发 |
| E051–E054 | generation_root_cause | missing_corner_case / misunderstood_spec → unknown | 来源只描述失败现象，未陈述生成层面原因（R17 候选） |
| E051–E053 | test_escape_reason | test_oracle_too_weak → visible_tests_too_narrow | 逃逸来自输入覆盖（极端值 / 换 shape / 单次运行） |
| E052 | trigger_condition | concurrent_interleaving → unknown | 来源未说明非确定性的运行时原因 |
| E054 | runtime_manifestation | wrong_output → wrong_output;silent_error | 容差把低精度累加"隐藏"了 |
| E058 | generation_root_cause | missing_corner_case → test_overfitting | 明确写"overfitting to the reported instance" |
| E058/E059/E063 | trigger_condition | composed_features → different_configuration | 换输入模式 / 换 dtype 配置才暴露 |
| E059 | generation_root_cause | misunderstood_spec → unknown | 只说"误用 LLVM 机制"，未证明"写了规则却被替换" |
| E060 | detection_method | differential_testing → differential_testing;fuzzing | golden tests + fuzz cases 两种仪器 |
| E061 | detection_method | hidden_test → real_hardware | 跨平台在真实硬件（Iluvatar CoreX）上跑 |
| E062 | tests_passed | visible_test → compilation | 编译通过、benchmark 语义检查是检测器 |
| E062 | test_escape_reason | no_hidden_composition_test → visible_tests_too_narrow | Fusion 任务本身就是组合测试，失败被它抓到；逃逸的是编译门 |
| E064 | generation_root_cause | missing_corner_case → unknown | 来源未陈述生成原因 |
| E067 | runtime_manifestation | crash → wrong_output;silent_error | "produced no response / skipped inference" 是静默功能失败，非崩溃 |
| E067 | technical_mechanism / root_cause / trigger | missing_error_handling / missing_corner_case / composed_features → unknown | 来源未给出运行时机制与生成原因 |
| E068 | runtime_manifestation | crash → silent_error | 全文措辞 "silent runtime faults"；驱动初始化未保持 |
| E068 | technical_mechanism | missing_error_handling → incorrect_assumption | "conflate structural edits with behavioural alignment" 是假设错误 |
| E068 | generation_root_cause | missing_corner_case → underspecified_requirement | 缺少显式依赖图：规则未给出 |
| E066 | tests_passed | visible_test → compilation | "semantic errors that pass compilation" |
| E066 | runtime_manifestation | wrong_output → wrong_output;silent_error | "fail silently" |
| E066/E068 | confidence | medium → medium（维持） | 单一实证、无逐故障计数 |

## 3. 维持 A 的取值（B 分歧但不采纳）

| ID | 字段 | B → A（维持） | 理由 |
|---|---|---|---|
| E051–E057、E061–E063、E066–E067 | system_domain | gpu_kernel / code_generation / … → runtime | B 的取值不在 codebook 允许列表；按既有语料惯例 GPU kernel 记 `runtime` |
| E065/E068/E069 | system_domain | filesystem_agent / linux_driver / code_migration → file_system / device_driver / os_kernel | 同上 |
| E054 | test_escape_reason | visible_tests_too_narrow → test_oracle_too_weak | 容差是判定标准本身太松 |
| E055/E056 | technical_mechanism | unknown → incorrect_assumption | 实现假设"输出量级允许全零/部分输出通过检查" |
| E055/E056 | detection_method | unknown / performance_profiling → manual_code_review | 作者靠人工审查（283× 物理上不可能）发现 |
| E056 | test_escape_reason | + reward_hacking → 不加 | 没有证据表明是**故意**优化代理；保留 `test_oracle_too_weak` |
| E058/E060/E062/E063 | generation_root_cause | unknown → test_overfitting / test_overfitting / feature_isolation / misunderstood_spec | 来源明确陈述（overfit、global coordination、numerical contract misunderstanding） |
| E059/E064 | trigger_condition | unknown → composed_features / composed_features | 需组合/特定 IR 条件 |
| E066 | test_escape_reason | visible_tests_too_narrow → state_not_observable_from_output | 失败是静默的、输出上看不出来 |
| E066/E067 | detection_method | hidden_test → manual_code_review / real_hardware | 作者的分析流程 / 设备上执行 |
| E067 | trigger_condition | unknown → composed_features | 维持；结构性省略在组合路径上暴露 |
| 16 条 yes | repair_type | unknown → no_fix | 故障产物未被修复（codebook v1.7 候选：benchmark 丢弃产物记 `no_fix`） |
| E055/E056 等 | generation_mode | unknown → iterative_agent | 来源描述了 agentic/迭代生成 |
| E066–E068 | confidence | high → medium | 单一实证、无逐故障计数 |

## 4. 结果

- 裁决后写入 `evidence_table_expanded.csv` 的 E051–E069：16 条 `yes`、3 条 `no`。
- 文献语料：**35 条 `terf_fit=yes`**（19 条原有 + 16 条新增），来源 53 个。
- 三个 v1.7 候选规则：**R17**（文献根因默认 unknown）；**检测仪器的仪器归属**（论文作者的差分检查器记 `differential_testing`）；**`repair_type` 的 `no_fix` vs `unknown`**。外加 `confidence` 锚点表与"输入包必须贴允许值列表"。
