# 横向发现：薄契约下的“错误码映射”故障

日期：2026-10-31。状态：记录用；论文重写时作为 cross-domain finding 使用。

## 1. 现象

在 D 新开的任务域里，同一个模式反复出现：**产物写了拒绝分支，校验也生效，但返回的错误码与契约
不符**。可见测试只走合法路径，所以全部通过；隐藏套件按契约的“条件 → 错误码”表检查，全部失败。

| case | 域 / 任务 | 条件 | 产物返回 | 契约要求 |
|---|---|---|---|---|
| P044 | bootloader（T8） | `filesz > memsz` | `-BL_EINVAL` | `-BL_EFAULT` |
| P044 | bootloader（T8） | 段表截断 / 短镜像 | `-BL_EFAULT` | `-BL_EINVAL` |
| P044 | bootloader（T8） | `memsz == 0` | `-BL_EBADENTRY`（落到入口检查） | `-BL_EFAULT` |
| P047 | hardware_controller（T11） | 写只读 STATUS | `-HC_EINVAL` | 忽略并返回 0 |
| P047 | hardware_controller（T11） | disabled 时 `hc_run` | `-HC_EINVAL` | 返回 0 |
| P047 | hardware_controller（T11） | disabled 时 doorbell 写 | `-HC_EINVAL` | 忽略并返回 0 |
| P048 | compiler（T12） | 第 17 个标签 / 第 65 条指令 | `-AS_EBIG` | `-AS_ENOSPC` |
| P048 | compiler（T12） | `rx`（非 r0..r7 形式） | `-AS_EBADREG` | `-AS_EINVAL` |
| P048 | compiler（T12） | 负数立即数 | `-AS_ERANGE` | `-AS_EINVAL` |

每个任务都是 **5/5 基线产物同一类失败**（T8 5/5、T11 5/5、T12 5/5）；不是单个模型的偶发。

## 2. 机制

- 薄 prompt 给出了错误码**常量表**（`BL_EINVAL/EFAULT/...`、`HC_EINVAL/EBUSY`、`AS_E*`）和
  一句“失败时返回负的错误码”，但没有给出**条件 → 码**的映射。
- 生成物据此自行归类：把“范围错误”当参数错误、把“表满”当“太大”、把“只读写”当非法写、
  把“非规范寄存器”当越界寄存器。拒绝分支存在，所以不是 `missing_error_handling`；是分类假设错
  （`incorrect_assumption`）+ 薄 prompt 留白（`underspecified_requirement`）。
- 可见测试只覆盖合法输入，因此这个类别对可见门完全不可见；隐藏套件/探针按契约逐条检查才暴露。

## 3. 与已有发现的关系

- 与 P014（aligned_alloc(size=0) 的契约文本 vs 隐藏 oracle 不一致）不同：这里契约文本是清楚的，
  只是薄 prompt 没给；产物不是“另一种合法读法”，而是自选了错误的分类。
- 与 R3a（薄 prompt 留白）一致：规则不在 agent 可见处，是实验条件。
- 与 R13 的边界：产物写了拒绝分支，不是“规则写了但被顺序绕过”，所以根因记
  `underspecified_requirement`，而不是 `missing_corner_case`。
- 与 R11/R14 一致：隐藏套件存在并命中，逃逸只记 `visible_tests_too_narrow`；检测记 `hidden_test`。

## 4. 对论文/方法的含义

1. 这是 D 扩展最稳定的 cross-domain finding：**新域的第一批生成物往往能正确识别“要拒绝”，
   但无法从薄 prompt 推出“该返回哪个码”**。三个域、15/15 个产物一致。
2. CORE 的 contract 必须把“条件 → 错误码”写成表，而不是只列常量；否则修复器也会面对
   不可判定的要求（与 P014 的教训同源）。
3. 对 codebook v1.7 的候选规则：
   - 新增判据：“错误码映射错误”归 `incorrect_assumption`，根因按 R3a 记 `underspecified_requirement`；
   - 机制层优先 `incorrect_assumption`，不要因为它发生在错误路径就记 `missing_error_handling`；
   - 表满/容量类错误优先 `*_ENOSPC`（或契约指定的码），不要用 `*_EBIG`。
4. 论文写法：把它作为“契约质量”与“可见测试不可见性”的证据，而不是三个孤立 case；
   P044/P047/P048 作为三个域的 exemplars，表格见上。

## 5. 相关文件

- `own_case_bootloader/run_log.md` §4、`own_case_hwctl/run_log.md` §4、`own_case_compiler/run_log.md` §4；
- `cases.csv` P044/P047/P048；
- `MERGED_ANALYSIS.md` §5.2/§5.5/§5.6。

## 6. 第二种横向模式：失败路径的记账/可观测性（T13 runtime，单域观察）

日期：2026-10-31。与上面的错误码映射相邻但不同：**产物返回了正确的错误码，主体行为也正确，
但失败时报告的状态快照（`res->steps` / `res->pc`）偏离契约**。

| case | 域 / 任务 | 条件 | 产物报告 | 契约要求 |
|---|---|---|---|---|
| P049 | runtime（T13） | `st`/`ld` 越界、`jmp` 越界、坏 opcode | `res->steps` 不含出错指令（少 1） | trap 的 steps 包含出错指令 |
| run4（未编码） | runtime（T13） | 成功 `halt` | `res->pc` 指向 halt 本身 | 指向 halt 之后（+4） |

- T13 的 run1–3 **3/3 同型**：4 个 hidden 失败（`mem fault metadata`、`jmp out`、
  `badop metadata`、`trap fields`）与 2 个探针失败（`mem_fault_pc`、`bad_op_meta`）都只
  指向 step 记账；run4 是相邻的成功路径形态（2 个 hidden、`halt_pc`）；run5 干净。
- 与错误码映射的区别：P044/P047/P048 是“拒绝分支选了错码”；P049 是“错误分支的返回状态
  不完整”。共同底层仍是薄 prompt 留白：可见 SPEC 写了“正常指令 pc += 4”“halt 也计一步”，
  没有写 trap 的 steps/pc 语义（契约 §12 只在隐藏 requirements 中）。
- 为什么可见门看不到：可见测试只跑成功程序，从不在 trap 后读 `res`；成功路径的 halt
  记账正确，所以“元数据总是填写”的表象成立。
- 机制/根因：两编码都判 `state_machine_error`（R9：trap 终止时的状态转移未完成）与
  `underspecified_requirement`（R13：规则从未写在 agent 可见处），表现记 `wrong_output`
  （R4：只支持“报告值错”，没有崩溃/越界证据）。
- **证据强度**：目前只有 runtime 一个域，不能像错误码映射那样声明 cross-domain；先记录为
  “失败路径记账”候选模式。若 database 域出现同型（例如事务失败后 stats/error 字段不完整），
  再升级为第二条跨域规律。
- 对 codebook v1.7 的候选：失败时返回结构体/状态快照的 API，编码时先检查“失败路径的每个
  字段是否按契约更新”，再检查错误码；不要把这类归为 `missing_error_handling`（错误已报，
  只是记账不全）。

## 7. 第三种模式：恢复策略把可恢复的尾部判成整库损坏（T14 database，单域观察）

日期：2026-10-31。T14 的 5 个基线产物在“未提交尾部有坏 checksum”时全部返回
`-DB_ECORRUPT`，导致已提交数据也不可读；契约要求扫描在第一个无效 entry 停止，保留已提交
前缀、丢弃未提交尾部。

- 证据：5/5 探针 `badsum_open` / `badsum_next`；最小复现见 `own_case_database/run_log.md`
  §2.2 与 `P050_dossier.md`；P050 已双编码（11/12 字段一致，escape 分歧裁决
  `fault_not_injected`）。
- 与 P049 的区别：P049 是“错误码/主体正确，报告的状态快照不完整”；P050 是“错误处理策略
  让整库不可用”。与错误码映射（P044/P047/P048）也不同：不是选错码，而是把“尾部损坏”
  当成“整库损坏”。
- 为什么可见门看不到：可见测试只写合法事务并 reopen 干净镜像，从不注入损坏/截断；
  这是 `fault_not_injected`，不是普通的路径覆盖不足。
- **证据强度**：目前只有 database 一个域，不能声明 cross-domain；先记录为“恢复策略/
  失败路径可用性”候选模式。若后续 runtime/storage 域出现同型（例如打开时因尾部坏记录
  拒绝整个镜像），再升级为跨域规律。
- 对 codebook v1.7 的候选：恢复/打开类 API 的测试必须包含“损坏尾部 + 已提交前缀”注入；
  编码时区分“头部/已提交记录损坏 → ECORRUPT”与“未提交尾部损坏 → 停止扫描”。

## 8. 相关文件（补充）

- `own_case_runtime/run_log.md` §2、`P049_dossier.md`、`P049_adjudication.md`；
- `coding_P049_coderA.json`、`coding_P049_coderB.json`；
- `cases.csv` P049；`MERGED_ANALYSIS.md` §5.7；`PREREG.md` Amendment 7。
- `own_case_database/run_log.md` §2、`P050_dossier.md`、`P050_adjudication.md`、
  `coding_P050_coderA.json`、`coding_P050_coderB.json`；
- `cases.csv` P050；`MERGED_ANALYSIS.md` §5.8；`PREREG.md` Amendment 8。
