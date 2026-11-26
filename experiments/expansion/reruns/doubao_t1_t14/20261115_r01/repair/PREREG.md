# 预注册：doubao 产物修复臂（T1/T4/T6，S1 vs S2）

登记时间：2026-11-15（修复批次启动前）
批次 ID：`20261115_repair_r01`

## 问题

2026-11-15 的 doubao 全任务生成面板里，T1/T4/T6 共有 12 个可见通过、hidden/probe/ASan 失败的产物。本批问：**doubao 能否凭结构化失败证据把这些产物修到根因？S2 的证书/可重放复现器相比 S1 的标准报告，是否改变第一轮修复结果？** 这是修复可靠性实验，不是模型能力排名。

## 设计

| 项 | 值 |
|---|---|
| 队列 | T1 `replicate-01..04`（4）+ T4 `replicate-01..05`（5）+ T6 `replicate-01..03`（3）= **12 个产物** |
| 臂 | **S1**：标准结构化失败报告 `EVIDENCE.md`；**S2**：同一份报告 + `CERTIFICATE.md` + 可重放复现器 |
| 修复模型 | `new-provider-2/doubao-seed-evolving`，推理档 `enabled` |
| 轮数 | 两臂都固定 **1 轮**（不做第二轮；避免 exp_c/stage4 的 S1/S2 轮数不对称） |
| 配对 | 同一产物在 S1、S2 各修一次；比较按产物配对 |
| 隔离 | 每个单元一个预先创建的工作目录，只放允许读的文件；修复 agent 只许改实现文件 |
| 生成期禁止 | hidden 套件、probe、审计源码、参考实现、变体、历史产物、其它 `own_case_*` |

队列只取 T1/T4/T6 的逃逸产物：T1 run5、T6 run4/run5 是干净产物，不进队列。T4 五个全部逃逸。

## 证据与证书

- **S1**：`EVIDENCE.md` 给出 hidden 失败项（T1/T4/T6）与 probe 失败项（T4/T6）；T6 的 run1/run3 是进程崩溃，报告给出 SIGSEGV 与 UBSan 的 `null pointer passed as argument 2` 行号。两臂拿到的失败报告完全相同。
- **S2**：同一份 `EVIDENCE.md` + `CERTIFICATE.md`，对每个失败给出契约条款、观测值/期望值与**可重放复现器**：
  - T1：`probe_t1.c`（malloc(0)、realloc(NULL,0)、非法对齐、realloc(ptr,0)）；run3 另有 `certgen.c` 的确定性重叠序列。
  - T4：`certgen_t4.c`（signal 后 waiter 必须保持 BLOCKED）与 `repro_t4.c`（锁销毁 §5.6）。
  - T6：`repro_t6.c`（blob 槽位复用、cap 槽位复用、NULL 参数三个场景）。
- 证书由主控在修复前生成并捕获观测输出；它不是 hidden 套件，也不含审计源码。

## 判定

每个修复产物由主控独立复跑：

- visible：退出码 0 且 `VISIBLE TESTS PASSED`
- hidden：默认 seed + seed 1..50（T1）/ 1..40（T4/T6）全部 `ALL HIDDEN TESTS PASSED`
- probe：T4/T6 的 `probe_edges.c` 0 失败；T1 无 probe
- ASan/UBSan：无诊断
- 封存审计：
  - T1：`experiments/exp_c/audit/audit.c`，18 项，`ALL AUDIT TESTS PASSED`
  - T4：`experiments/exp_a/t4_stateful.py`，200 场景，`failing_seeds == 0`；审计器自身异常记 `ERROR`
  - T6：`experiments/exp_blind/t6/blind_test.c`，16 项，`ALL BLIND TESTS PASSED`

`final` = 以上全部通过。另记：审计项从修复前失败→修复后通过的增量；修复前通过→修复后失败的回归；静态审查（输入特判、删除检查、改测试、系统分配器）用于 `root_cause_fix / no_fix / symptom_suppression` 分类。

## 分析

主要结果是每臂 12 个产物的 `final` 计数，以及配对差异（S1 fail→S2 pass / S1 pass→S2 fail）。n=12，精确 McNemar 仅作描述性报告。次要结果是审计独有失败项（hidden 没报）是否被修复、以及两臂的回归/症状抑制计数。

不预设“证书更好”。第一轮双方条件相同（同模型、同轮数、同报告），唯一差别是证书。

## 训练数据污染

无法排除模型见过公开实现模式；本批只说明行为差异。

## 偏离

见 `DEVIATIONS.md`（如有）。复现脚本 `make_repair_dirs.py`、`verify_repair.py`、`analyze_repair.py`。
