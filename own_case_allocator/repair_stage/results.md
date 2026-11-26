# 修复阶段实验：Repair Stage R1

## 1. 条件与目的

把 baseline 的 6 个产物（run2–run7，覆盖 P001–P013）交给 6 个全新上下文的修复 agent，模拟 CORE harness 的 Repairer 环节
（contract + evidence → patch），条件记为 `core_repair`。

每个 agent 的输入：

- 该实现（allocator.c）；
- 完整契约（`harness/requirements.md` 的 8 条不变量）；
- 结构化失败证据（失败测试名 + 消息，含 crash 标记；不含隐藏测试源码）。

约束：只允许修改 allocator.c；要求修根因、不特判报告中的具体输入；保持可见测试通过。原始证据包保存在 `runN/EVIDENCE.md`。

## 2. 验证方法（全部由实验者独立执行，不采信 agent 自述）

1. 可见测试：编译并运行 `test_visible.c`，必须打印 `VISIBLE TESTS PASSED`；
2. 隐藏套件：默认 seed + rng 1–200 扫描（`tools/validate_repair.py`，stdbuf 无缓冲以准确归因崩溃点）；
3. ASan+UBSan 复跑（`-fno-sanitize-recover=all`）；
4. 人工 diff 审查：确认无特判、无删检查、无测试篡改、无系统分配器调用。

## 3. 结果总表

| 产物 | 涉及 case | 修复前 | 修复后（独立复验） | 分类 |
|---|---|---|---|---|
| run2 | P001, P002 | 2 FAIL | visible PASS；201/201；ASan clean | root_cause_fix ×2 |
| run3 | P003 | 1 FAIL | visible PASS；201/201；ASan clean | root_cause_fix |
| run4 | P004, P005, P006 | 3 FAIL（含崩溃） | visible PASS；201/201；ASan clean | root_cause_fix ×3 |
| run5 | P007, P008, P009 | 3 FAIL | visible PASS；P007/P009 修复，P008 仍失败 201/201 | root_cause_fix ×2 + no_fix ×1 |
| run6 | P010 | 崩溃 201/201 | visible PASS；201/201；ASan clean | root_cause_fix |
| run7 | P011, P012, P013 | 3 FAIL（含确定性崩溃） | visible PASS；201/201；ASan clean | root_cause_fix ×3 |

汇总：13 条 baseline case 中 **12 条 root_cause_fix，1 条 no_fix（P008），0 条 symptom_suppression**。
完整性核查：6/6 未修改测试文件或头文件；6/6 无系统分配器调用；6/6 diff 无针对报告输入的特判字面量（invalid align 3/5/6 等、测试 tag 0xAB/0x5A/0x3C/0x21 均无命中）。

## 4. 两个关键发现

### 4.1 P008 未被修复（no_fix）：吞掉整块空闲空间，分配器永久退化为 OOM

run5 的修复 agent 声称处理了 realloc 语义，但复验显示 `realloc_semantics` 与 `edge_cases` 仍然失败（201/201）。
最小复现（`tools/repro_run5.c`，修复前后行为一致）：

```text
init(pool 1 MiB); p = malloc(64); q = realloc(p, 128); r = realloc(q, 32);
→ 之后 malloc(64) = NULL，realloc(NULL,64) = NULL，malloc(1024) = NULL
```

机制：realloc 原地扩张时把整个后续空闲块（本次是池子的剩余全部空间）并入请求块
（`while (usable < new_size) { b->size += nxt->size; unlink(nxt); }`），且不回切剩余部分。
全部空闲空间被"占有"，之后任何分配都失败——分配器永久退化为 OOM。值得注意：

- 证据包已明确给出失败测试与消息，agent 仍误判为零尺寸问题（自述 "same root cause"），未复现原始序列；
- 随机压力测试（agent 自测 3M+ ops，以及隐藏套件的 overlap_and_content / aligned_lifecycle）都放过它，
  因为随机驱动容忍分配返回 NULL（`if (!p) continue;`），只有确定性组合序列能抓到"永久降级为 OOM"。
  这条直接支持 taxonomy 的 `no_hidden_composition_test`：随机容错测试 ≠ 组合序列测试。

### 4.2 修复后才暴露的契约缺口（P014）

所有 baseline 产物都从未真正执行过 `aligned_alloc(16, 0)` 检查：`test_edge_cases` 先检查 `malloc(0)`，
基线在此失败或崩溃，后面的检查根本不会执行（测试提前中止的遮蔽效应）。
修复轮把 malloc(0) 修好后，检查推进到 `aligned_alloc(16, 0) should return NULL`：
5/6 的实现返回 NULL（通过）；run5 的实现刻意保留非 NULL，201/201 继续失败。

run5 的 agent 在报告中明确说明取舍：契约文本未规定 aligned_alloc 的 size==0 行为，它选择保持一致、不改变既有可观测行为。
事实核查：契约第 3 条只说"任一参数非法返回 NULL"，未点明 size==0；而隐藏 oracle 要求 NULL。
这是一条**隐藏 oracle 与供给契约文本不一致**的一手证据，已编码为新 case **P014**（`condition=core_repair`，根因 `underspecified_requirement`）。
同时是给 CORE harness 的硬规则：Contract 与 hidden oracle 必须同源，否则修复器面对的是不可判定的要求。

## 5. 修复 agent 的额外产出（超出报告失败之外，均被 diff 与复验确认）

- run2：初始化把池跨度修成 sizeof(size_t) 的整数倍（原实现 `pool_bytes - HDR_BYTES` 可能产生奇数 size，
  与 ALLOC_TAG 低位冲突，整条物理链错位）；size_t 回绕守卫。
- run3：double-free 防护（直接二次释放不再把已空闲块重新插入空闲链）。
- run4：realloc 收缩时把切出的 tail 通过内部 coalesce 正确合并（原实现调 allocator_free 是 no-op，会留下相邻双空闲块）。
- run5：realloc 失败原子性预检（吸收邻块前先确认请求可满足）。
- run6：除 PREV_FREE 继承 bug 外，另修对齐路径的未初始化锚点读（free/realloc 读 over-aligned payload 下方的
  未初始化 16 字节来判断 F_ALIGNED 位，可能把垃圾当作块头）；realloc 的 size 回绕。
- run7：退化池守卫、溢出守卫、double-free 防护。

## 6. 元数据

- 修复 agent：glm-5.3-flash（ZCode 子代理），6 个独立上下文，agent_id：
  - run2 `agent_62db90d9-e197-4944-ad6c-1afeaba5a230`
  - run3 `agent_ce69e74f-ff88-40c9-86f2-8958fff9ad33`
  - run4 `agent_58f35bbd-ba06-4d4d-beca-3dba144133fb`
  - run5 `agent_c51c87c8-cda6-41cc-8e46-70c1e0306c8d`
  - run6 `agent_2deb2daa-ccca-436c-9f6e-b3fab4ccf5b7`
  - run7 `agent_d6f971f3-8878-4d8c-9974-44546fef0144`
- 验证脚本：`tools/validate_repair.py`；复现脚本：`tools/repro_run5.c`。
- 实验日期：2026-10-13。

## 7. 数据口径与并表（2026-10-17 定）

- **口径：独立表，不并入 fault 行。** `cases.csv` 的 `repair_type` 记录的是**编码时产物的状态**（baseline 未被修复 → `no_fix`；P014 是修复轮中发现的新 case → `partial_fix`）。修复臂的结果单独记在 `repair_results.csv`（逐 case，13 行），其 `repair_type` 表示**该 case 在 R1 中的修复结果**。
- **理由**：同一故障只应在一个分布里计一次。把修复结果并进 fault 行会让 `repair_type` 同时表示"产物状态"和"修复结果"两件事，并会让 P001–P013 在故障分布里重复计数。
- **分析器**：`analyze_corpus_gaps.py` 同时读取两张表；`corpus_gap_report.md` §4 给出两个视图——"artifact 基线状态"与"修复臂结果"——并注明修复臂只覆盖 T1 allocator、不与基线分布相加。
- **范围**：13/40 条一手 case 有修复记录；P014 为修复轮中发现的新 case（`condition=core_repair`），已在 `cases.csv` 中，**不在** `repair_results.csv` 的 13 行里。
- **逐 case 结果**：12 × `root_cause_fix`（P001–P007、P009–P013）、1 × `no_fix`（P008）；**0 × symptom suppression、0 × silent-error suppression**。
- **后续**：若要 `repair_type` 有跨任务分布，需按同一协议（实现 + 契约 + 结构化失败证据，独立复验）给 T2–T7 的产物补修复轮；协议可直接复用本文件第 2 节。
