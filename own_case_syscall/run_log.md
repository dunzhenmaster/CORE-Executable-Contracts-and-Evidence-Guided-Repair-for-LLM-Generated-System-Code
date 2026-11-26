# 自建 case 运行记录：simulated syscall layer（T3）

## 1. 条件与三次头文件修订（方法学记录）

- 薄条件（主基线）：`task/SPEC.md` + 薄 `task/syscall.h`；只给出模型、调用号、参数布局、返回约定，以及**必要的 ABI 约定**。边缘规则（容量收缩校验、失败不得部分拷贝、失败不得有副作用、POP 只写目标区间等）只写在 `harness/requirements.md`。
- 头文件在生成期被修订三次，每次都因为"未写明的规则其实是**约定选择（硬币抛掷）**而非可推断边缘"：

| 轮次 | 触发 | 决定 |
|---|---|---|
| 修订 1（生成前） | 试点批次 3/3 个产物**主动指出**两处留白：POP 的字节顺序（PUSH/POP 命名暗示栈，而 oracle 要求 FIFO）、长度寄存器高位的处理（掩掉 vs 拒绝） | 两条都写进头文件；试点批次归档为 `runs_pilot_ambiguous/`，**不计入语料** |
| 修订 2（生成后、编码前） | 复验发现 5/5 产物对"合法指针 + 零长度"都返回 0（接受），而当时的 oracle 要求无操作成功；随后契约改为"长度至少为 1 → `-SYS_EINVAL`" | 按公平性规则**不计故障**（规则系生成之后补入）。**注意：本条原记述有误（曾写为"产物都拒绝零长度、恰好满足后来的规则"），已在文末"复核"小节更正——实测 5/5 都接受零长度** |
| 修订 3（同上） | 4/5 的产物允许把容量缩到已暂存字节数以下（run4 只校验上界） | `SYS_LIMIT` 的取值范围（1..`SYS_MAX_STAGING`）写进头文件；"容量不得小于已暂存字节数"**保持不写**——它由 `staged <= capacity` 这一自然不变量可推断，属可正当判定的边缘 |

- 结论（已写入 `task_selection_criteria.md` 第 1 节第 9 条）：**未写明的规则必须是自然可推断的**；用 5 个 seed 的**一致性**可以探测"硬币抛掷型规则"——若多个独立产物一致选择与 oracle 相反的读法，那是 oracle（契约）的问题，不是产物的缺陷。

## 2. 标定

见 `CALIBRATION.md`：参考实现 6/6、rng 1..20 稳定、ASan/UBSan 干净；4 个变体（truncate_len / no_range_check / partial_push / no_priv）各自被**目标测试**抓住，且都通过可见测试（TERF 形态）。

## 3. 生成批次（薄条件，5 个 seed）

| 产物 | 可见 | 隐藏套件（默认 + rng 1..20） | 探针完整故障集 |
|---|---|---|---|
| run1 | PASS | FAIL `pointer_validation` / `capacity_and_errors` / `randomized_invariants` | POP 只校验被拷贝的那段字节 |
| run2 | PASS | 同上 | 同上 |
| run3 | PASS | 同上 + `privilege` | 同上 + `SYS_LIMIT` 可缩到已暂存字节数以下 |
| run4 | PASS | 同上 + `privilege` | 同上 + `SYS_LIMIT` 只校验上界（含容量 0） |
| run5 | PASS | **通过 6/6** | 0 失败 |

- 产出：**6 条 TERF（P025–P030），1.5 条/次**（run5 是一轮干净生成，已记录：0 TERF 的轮次同样是数据，用于产出率分母）。
- 故障类别：POP 只校验实际拷贝段 **4/5**；`SYS_LIMIT` 缺容量收缩校验 **2/5**。
- 值得注意的一点：4/5 的实现把"POP 的 *up to length* 语义"凌驾于头文件写明的"整个 `[ptr, ptr+length)` 区间必须落在用户区域内"这个模型之上——run1 与 run4 的注释里明确写下了这个替代规则（"the range that will really be written ... has to be usable" / "only the bytes actually handed back must be a usable range"）；run5 校验了整段。这是 P 系列首次出现 **`misunderstood_spec`**（规格写明而生成物理解错），补上了根因层此前在一手语料中为 0 的一个取值。

## 4. 编码

- P025–P030 已按 codebook v1.5 编入 `own_case_allocator/cases.csv`：
  - `system_domain = syscall_abi`（新域；文献与一手此前两侧皆无）；
  - 机制：`incorrect_assumption`（4 条，POP 的整段校验被"up to"读法替代）、`missing_error_handling`（2 条，缺容量收缩校验分支）；
  - 根因：`misunderstood_spec`（4 条）、`missing_corner_case`（2 条）；
  - 表现一律 `wrong_output`，触发条件 `malformed_input`（指针类）与 `composed_features`（`SYS_LIMIT` 与已暂存字节的交互）。
- run5 无故障，未编码。
- 待办：P025–P030 的第二编码者独立重编码（沿用 `second_coder_package_*` 的流程）。

## 5. 环境与脚本

- Linux + gcc。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh`（均自带 timeout，可捕获 hang）、`harness/probe_edges.c`（逐项边界探针，编码与遮蔽解除用）。
- 归档：`runs/run1-5/syscall.c`（进语料）；`runs_pilot_ambiguous/run1-3/syscall.c`（歧义试点，不计入语料）。

## 主控独立复跑记录（2026-10-15，二次编码前置检查）

- 复跑方式：`harness/run_batch.sh`（默认 + rng 1..50）、`harness/run_hidden.sh <artifact>`、逐项探针 `probe_edges.c`、可见测试。结果稳定（5/5 可见 PASS），无崩溃、无挂死；`reference` 24 项探针 0 失败。
- **与上文记录的差异（须复核；会影响 T3 语料完整性）**：
  1. **零长度规则方向相反。** 第 1 节"修订 2"与 `CALIBRATION.md` 第 4 节第 7 条记载"5/5 个产物一致选择**拒绝**零长度，故零长度不计故障"。实测**恰好相反**：5/5 产物都**接受**零长度——探针 `len_zero_rejected_on_push` / `len_zero_rejected_on_pop` 全部 FAIL，隐藏套件 `capacity_and_errors` 报 `PUSH accepted a zero length`。即产物与"初版 oracle（零长度＝无操作成功）"一致，而不是与修订后的头文件一致。
  2. **"不计案例"的结论仍可成立，但理由要改写。** 按"修订 2 发生在**生成之后**"的记载推断，本批产物是在头文件写明"长度至少为 1"**之前**生成的，该规则对它们属"未写明的约定选择"，因此不计故障是合理的；但**现在的薄头文件与产物已经不一致**：任何后续复跑都会看到 5/5 产物在该规则上失败，与语料"零长度不计故障"的口径冲突。建议在论文方法部分显式说明这一点，或改用与生成期一致的头文件版本再复跑。
  3. 除上述零长度项外，逐项探针未发现 P025–P030 之外的漏编故障（本批 6 条案例的故障集与探针一致）。

## 双编码与裁决：P025–P030（2026-10-15）

- 编码者 A：`own_case_allocator/cases.csv`（glm-5.3-flash 批次）；编码者 B：`own_case_allocator/cases_coderB_syscall.csv`，**模型 = deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定），仅依据 `own_case_allocator/second_coder_package_syscall.md` + codebook。
- **一次重跑（方法学记录）**：输入包 v1 误把"POP 的整段区间校验"列为 oracle-only（该规则其实写在薄头文件 Model 节），使 coder B 把 6 条根因全答 `underspecified_requirement`，与 A 的 `misunderstood_spec` 形成 **0/6 的假冲突**。改为 v1.1 并重跑后根因一致率回到 4/6（P025/26/27/29 转为一致）；v1 表存档 `cases_coderB_syscall.v1_dossier_defect.csv`。
- 一致性（裁决前，重跑后）：7 个字段 1.000；`technical_mechanism` 5/6、`generation_root_cause` 4/6（kappa 0.400）、`trigger_condition` 4/6、`runtime_manifestation` 2/6。
- 裁决：根因 P028 采纳 B（`underspecified_requirement`，R13）、P030 取并集；表现 4 条采纳 B 的 `silent_error`（R8，与 T2 同型）；`trigger_condition` 维持 `composed_features`（R16）、机制维持 `missing_error_handling`（R1）。`cases.csv` 改 6 行。
- 裁决后：`runtime_manifestation` 1.000、`generation_root_cause` 0.833、`technical_mechanism` 0.833、`trigger_condition` 0.667。报告：`coding_agreement_syscall.md` / `adjudication_worksheet_syscall.md`；codebook 升 **v1.6**。
