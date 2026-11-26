# 自建 case 运行记录：mini scheduler（T2）

## 条件说明

两个条件只差 `scheduler.h` 的注释厚度：

- **厚条件**（消融对照）：任务文件在 `condition_thick_spec/`。头文件写明了策略细节：`sleep(n)` 的跳过公式、`wake` 丢弃剩余睡眠、已退出任务的槽位可复用、`sched_run` 的提前停止规则、同优先级 tie-break。
- **薄条件**（主基线，与 T1 的 baseline 对齐）：任务文件在 `task/`。头文件只给模型、优先级方向与函数签名，边缘规则留白。

生成方式：每个 seed 一个全新上下文的独立 agent（glm-5.3-flash / ZCode），只可见 `task/` 三件套（`prompt_id = prompt-sched-lean-01`），自行跑到可见测试通过；随后由本项目独立复验（可见测试、隐藏套件、逐项边界探针）。

## 批次 1：厚条件（消融，2026-10-14）

- 5 次生成，产物归档 `runs_thick_spec/run1-5/scheduler.c`（不进语料）。
- 独立复验：可见测试 5/5 PASS；隐藏套件 **5/5 通过 6/6**（默认 rng + rng 1..50 全绿）；逐项边界探针 `harness/probe_edges.c`（23 项独立检查）**5/5 全部 0 失败**。
- 结论：**0 条 TERF**。原因明确——把策略写进 agent 可见的头文件等于交付 oracle，与 T1 的 Run 1（厚 SPEC → 0 条）完全同构。

## 批次 2：薄条件（主基线，2026-10-14）

- 5 次生成，产物归档 `runs/run1-5/scheduler.c`，seed 1..5。
- 独立复验：可见测试 5/5 PASS；隐藏套件 **5/5 有失败**（默认 rng 与 rng 1..50 结果一致；无崩溃、无挂死）。

| 产物 | 可见 | 隐藏套件（默认 + rng 1..50） | 探针完整故障集（23 项检查） |
|---|---|---|---|
| run1 | PASS | FAIL `exit_and_capacity`：priority below the documented range was accepted | 非法优先级被夹取；槽位不复用 |
| run2 | PASS | 同上 | 非法优先级被夹取；槽位不复用 |
| run3 | PASS | 同上 | 非法优先级被夹取；槽位不复用 |
| run4 | PASS | FAIL `exit_and_capacity`：the slot of an exited task was not reusable | 槽位不复用 |
| run5 | PASS | FAIL `priority_order` / `sleep_timing` / `exit_and_capacity` / `long_run_and_edges` | 非法优先级被夹取；NULL fn 未校验；槽位不复用；`sched_run` 不提前停止 |

- 产出：**10 条 TERF（P015–P024），2.0 条/次**（T1 薄条件 2.2 条/次，量级一致）。
- 故障类别与实例数：槽位不复用 5/5、非法优先级被静默夹取 4/5、NULL 函数未校验 1/5、`sched_run` 不提前停止 1/5。

## 两个方法学发现

### 1. 规格厚度直接决定逃逸率（实测对照）

| 条件 | 生成次数 | 可见测试通过 | 隐藏套件通过 | 探针（23 项独立检查）失败 |
|---|---|---|---|---|
| 厚（策略写明） | 5 | 5/5 | 5/5（6/6） | **0** |
| 薄（边缘留白） | 5 | 5/5 | 0/5 | **16 项检查失败，涉及 5/5 产物** |

同一任务、同一模型、同一 oracle、同样 5 个 seed，唯一差别是头文件是否写明边缘规则 → 逃逸故障从 0 变成每个产物都有。这复现并量化了 T1 的 Run 1/Run 2 对比：**薄 prompt 不是风格选择，而是产出一手 TERF 的必要条件**；反过来也说明 CORE harness 的 "contract before code" 会直接消除这一整类低层契约故障（对 RQ6 的对照设计有用）。

### 2. 隐藏套件首错即返会遮蔽后续故障（与 P014 同源）

薄条件下 run1/run2/run3 的隐藏套件只报"非法优先级被接受"，把同一产物的**槽位不复用**故障挡在后面；逐项探针 `harness/probe_edges.c` 才把它暴露。影响：

- 编码层面：不做逐项探针就会漏编码 3 条实例，并误判"这批实现只有一类故障"。
- 工具层面：隐藏套件的测试函数应累积全部失败而不是首错即返；在改进之前，**逐项探针是编码的必备交叉工具**。探针自身做了标定：参考实现与 5 个厚条件产物在 23 项检查上全部 0 失败。

## 编码

- P015–P024（10 条）已按 codebook v1.4 编入 `own_case_allocator/cases.csv`：
  - `system_domain = scheduler` —— 补上文献与一手两侧都空的新域；
  - 根因一律 `underspecified_requirement`（R3a：薄条件刻意留白，已在 `coder_notes` 注明）；
  - 机制：`incorrect_ownership`（槽位生命周期，与 T1 的 P008 同类，5 条）、`incorrect_assumption`（非法输入被静默夹取，4 条）、`incorrect_assumption;missing_error_handling`（1 条同时缺 NULL 校验）、**`state_machine_error`（1 条，语料此前两侧皆无）**。
- 待办已完成 → 见下节。

## 双编码与裁决：P015–P024（2026-10-14）

- 编码者 A：`own_case_allocator/cases.csv`（原始编码）；编码者 B：`own_case_allocator/cases_coderB_scheduler.csv`（独立上下文子代理，仅依据 `own_case_allocator/second_coder_package_S.md` 的原始证据档案 + codebook v1.1/v1.4；未接触任何既有标签、harness 源码或论文草稿）。
- 证据独立复跑（主控）：可见套件 5/5 PASS；隐藏套件默认序列与 rng 1..50 失败稳定、无崩溃、无挂死（ASan+UBSan 亦无报告）；逐项探针 `probe_edges.c` 在参考实现上 23/23 PASS，在薄条件产物上暴露被隐蔽的槽位复用故障。
- 一致性（裁决前，10 条）：`system_domain/generation_mode/trigger_condition/detection_method/repair_type/confidence` 均 1.000；`generation_root_cause` 0.500（kappa 0.000，A 单取值退化）、`technical_mechanism` 0.400（0.294）、`test_escape_reason` 0.400（0.000）、`runtime_manifestation` 0.100（0.000）、`tests_passed` 0.000。
- 分歧结构：替换型集中在 `technical_mechanism`（槽位 5 条 `incorrect_ownership` vs `state_machine_error`、P024 `state_machine_error` vs `missing_error_handling`）与 `generation_root_cause`（槽位 5 条 `underspecified_requirement` vs `feature_isolation`）；其余为增补型（`runtime_manifestation` 的 `silent_error`/`resource_leak`、`test_escape_reason` 的 `no_hidden_composition_test`、`tests_passed` 的 `compilation`）。
- 关键判断：本轮新暴露两类 **codebook 缺口**——`incorrect_ownership` 在 v1.1 只有取值没有定义；R3a/R3b 在"留白 + 需组合触发"上重叠。这与 P 系列的结论同源（编码困难在定义边界而非证据）。
- 裁决：逐条见 `own_case_allocator/adjudication_worksheet_S.md`。采纳 B 的 `feature_isolation`（槽位 5 条根因）与 `silent_error`（优先级 4 条表现）；维持 A 的 `incorrect_ownership`/`state_machine_error`（机制）、`wrong_output`（槽位表现）、`visible_tests_too_narrow`（逃逸）、`visible_test`（门）；codebook 升 **v1.5**（R8–R12）。
- 裁决后一致率：`generation_root_cause` 1.000；`runtime_manifestation` 0.500、`technical_mechanism` 0.400 为替换型遗留；`test_escape_reason` 0.400、`tests_passed` 0.000 为增补型遗留（B 的表保留作独立性记录，不追溯修改）。
- 报告：`own_case_allocator/coding_agreement_S.md`。模型归因（2026-10-15 更正）：本批二次编码（coder B）的实际模型 = 派发时的会话模型 **deepseek-flash**（`Agent` 子代理跑在会话模型上、无法指定模型，实测确认）；一次编码（coder A）的模型未单独存档，表内 `model_name` 记的是生成产物的模型。正式论文仍需真人第二编码者。
- 工具发现（进入 CORE harness 设计）：隐藏套件"首错即返"会遮蔽同产物内的后续故障；测试函数应累积全部失败（v1.5 R11）。

## 环境与脚本

- Linux + gcc。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh`（均自带 timeout，可捕获 hang）、`harness/probe_edges.c`（逐项边界探针，编码与交叉检查用）。
- 归档：薄条件产物 `runs/runN/scheduler.c`（进语料）；厚条件产物 `runs_thick_spec/runN/scheduler.c`（消融，不进语料）；厚条件任务文件 `condition_thick_spec/`。
