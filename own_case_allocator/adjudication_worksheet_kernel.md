# 裁决工作表：P031–P036 双编码分歧（T4 kernel，2026-10-15）

## 1. 背景与原则

- 编码者 A：`cases.csv`（glm-5.3-flash 批次的一次编码）；编码者 B：`cases_coderB_kernel.csv`（**deepseek-v4-pro**，经 `CreateWorkflow` 的 `subagent_model` 显式指定；独立上下文，仅依据 `second_coder_package_kernel.md` 与 codebook v1.5；交回时已声明未读禁读文件）。
- 分歧（裁决前）：`runtime_manifestation` 3/6、`technical_mechanism` 3/6、`generation_root_cause` 3/6、`detection_method` 2/6；其余字段全 1.000。
- 原则同前：定义优先、定义不足则补规则（写入 codebook **v1.6**）、裁决须解释"B 为何可辩"。分歧先按**替换型/增补型**分类。

## 2. 分歧分类

| 字段 | 案例 | A | B | 类型 | 裁决 |
|---|---|---|---|---|---|
| `technical_mechanism` | P032/P033/P036 | `lost_wakeup` / `state_machine_error`（二者各 1） | A 的标签 **+** 另一个 | 增补型 | 维持 A |
| `runtime_manifestation` | P034/P035 | `wrong_output;silent_error` | `wrong_output` | 缩窄型 | 维持 A |
| `runtime_manifestation` | P032 | `wrong_output;silent_error` | `wrong_output;hang` | 替换型 | 维持 A |
| `generation_root_cause` | P031/P033/P036 | `missing_corner_case` | `misunderstood_spec` | 替换型 | 维持 A |
| `detection_method` | P031/P032/P033 | `hidden_test` | `hidden_test;runtime_invariant` | 增补型 | 维持 A |
| `detection_method` | P036 | `hidden_test` | `runtime_invariant` | 替换型 | 维持 A |

## 3. 逐类裁决与规则

### R15 `technical_mechanism`：`lost_wakeup` vs `state_machine_error`（P032/P033/P036）

- B 的意见：broadcast 故障既"唤醒丢失"又是"状态转移没发生"，应两者都标；signal 故障同理。
- **裁决：维持 A 的单一标签**（broadcast = `lost_wakeup`，signal = `state_machine_error`）。
- 依据：两类故障的可观测差异是明确的。broadcast（P031/P033/P036）的观测是**唤醒从未送达**——等待者永远停在 `K_BLOCKED`，`k_run` 返回 0 步、系统无法推进；signal（P032/P034/P035）的观测是**错误的转移确实发生了**——等待者在**未持有锁**的情况下被置为 READY 并从 `k_cond_wait` 返回。若两类互相加标签，语料里 `lost_wakeup` 与 `state_machine_error` 会互相污染，而 `lost_wakeup` 正是 T4 想补的一手空缺（此前两侧皆无）。
- v1.6 规则 R15 写死该边界（"没送到" vs "送错了"），并要求同一产物的两类故障分别成条、不互加标签。

### R13 `generation_root_cause`：`missing_corner_case` vs `misunderstood_spec`（P031/P033/P036）

- B 的意见：头文件写明了 broadcast 语义，产物没做到 → 读规格错误 → `misunderstood_spec`。
- **裁决：维持 A 的 `missing_corner_case`。**
- 依据：该产物的 broadcast **确实写了**遍历全部等待者的循环（`while (C->n > 0) { … q_push_front(…) … }`），失败点是它调用的授权助手 `lock_grant` 在锁仍被持有时**提前 `return`**，于是第二个及以后的等待者被这条短路挡住。这符合 codebook 对 `missing_corner_case` 的定义（"写了相关校验/逻辑，但被顺序、短路或边界条件绕过"），而不符合 `misunderstood_spec`（后者要求生成物**主动替换**成另一条规则——本产物没有任何替代读法的注释，循环的意图就是 broadcast）。对比 signal 案例（P032/P034/P035）：那些产物**没有**"等待移交锁"这条逻辑，而是直接把等待者当"可继续运行"，两者都标 `misunderstood_spec`。
- v1.6 规则 R13 写死判据顺序：先问"规则写进 agent 可见处没有"；写了再看"生成物是替换了它（`misunderstood_spec`），还是写了却被绕过（`missing_corner_case`）"。

### R4 `runtime_manifestation`：`silent_error` 与 `hang`（P032/P034/P035）

- B 的意见：signal 故障只观测到返回错值（`wrong_output`），不该有 `silent_error`；P032 还应加 `hang`。
- **裁决：维持 A 的 `wrong_output;silent_error`（P032/P034/P035），并**不加** P032 的 `hang`。**
- 依据：(1) `silent_error` 的判据是"把非法状态改成**表面合法值**"——这些产物把等待者置为 READY（表面就绪）而它并不持有锁，正是该判据；`wrong_output` 只描述了返回值出错，漏掉了"内部状态被伪装成合法"这一半。(2) `hang` 归属 P033：同一产物（seed 2）的 broadcast 才会让系统停住，而 P032 那条与 `hang` 无关——run2 的 `randomized_invariants` **通过**，说明该系统并未普遍卡死；按 R4（按各自的观测标注，不因同产物别处出现某种表现而补标签），P032 不加 `hang`。

### R14 `detection_method`：`hidden_test` vs `runtime_invariant`（P031/P032/P033/P036）

- B 的意见：这些故障里有几条是逐项探针 `probe_edges.c` 报出的，应记 `runtime_invariant`。
- **裁决：维持 A 的 `hidden_test`。**
- 依据：`probe_edges.c` 是**实验者自建**的逐项 oracle，与隐藏套件同属一个"隐藏 oracle"仪器，只是其 check 不因"首错即返"而被遮蔽；因此它报出的故障仍属 `hidden_test`，"是套件报出还是仅探针报出"记入 `coder_notes`。`runtime_invariant` 在 codebook 里与 `sanitizer`/`fuzzing`/`differential_testing` 并列，指的是**针对被测代码自身**的运行时不变式/断言检测，不是实验者的探针。
- 值得记录：本轮两位独立 coder B（T4 与 T2 的 v4-pro 辅助复标）都独立把"仅探针报出"的条目读成 `runtime_invariant`——说明 v1.5 的 `detection_method` 未写死该边界，B 的读法**可辩**。v1.6 规则 R14 已写死，供后续编码者对齐。

## 4. 对 `cases.csv` 的修改

**无。** 本轮四类分歧经上述规则复核后全部维持 A 的取值，`cases.csv` 的 P031–P036 六行不做修改（仅在本工作表与一致性报告中记录裁决过程）。

## 5. 遗留与限制

- 裁决后一致率与裁决前相同（因为 A 未改动、B 的表按"独立性记录"保留不追溯修改）：`technical_mechanism` 0.500、`runtime_manifestation` 0.500、`generation_root_cause` 0.500、`detection_method` 0.333。其中 `technical_mechanism`/`runtime_manifestation`/`detection_method` 的分歧**全部是增补型**（B 的标签集 ⊇ A 的），`generation_root_cause` 的 3 条是替换型。
- **本轮的增益在规则而非收敛**：R13（规格写明后的三种"错法"）与 R15（唤醒"没送到" vs "送错了"）都是 T1/T2 未暴露的边界，属于 T4 才出现的新机制类；R14 是检测仪器归属的歧义。
- 编码者 B（deepseek-v4-pro）不是人类编码者；正式论文仍需真人第二编码者按 codebook v1.6 复核。
- 另一处独立于双编码的问题（见 `own_case_concurrency/run_log.md` 的"主控独立复跑记录"）：run1 的探针报了 `cond_signal_wakes_only_one` 失败，但该产物在隐藏套件 `condvar_wait_signal` 上通过，语料当时未为它建条（同类在 run2/3/4 都建了）。**2026-10-15 已由用户补编为 P038（机制 `lock_order_inversion`，该机制的首个一手实例）**。因此 **T4 的案例集是 P031–P038（7 条）**：本报告与 `cases_coderB_kernel.csv` 只覆盖 P031–P036，**P038 的第二编码尚未做**（kernel 输入包第 5 节也把 run1 的 signal 故障列为"不计案例"，同样需要随 P038 更新后再补一次编码）。
