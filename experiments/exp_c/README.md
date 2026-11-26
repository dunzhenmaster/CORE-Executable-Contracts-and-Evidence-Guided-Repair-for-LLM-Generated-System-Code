# 实验 C：修复可靠性 + untouched final audit

日期：2026-10-29。目的：审稿人要求的“independent repair audit”——修复后的产物在一个
**修复前写好、封存、修复 agent 从未见过**的审计集上表现如何；以及 CORE 风格的证书相比
标准失败报告是否改变修复结果。

## 1. 设计

- 队列：T1 allocator 的 6 个 baseline 产物 `own_case_allocator/runs/run2..run7`
  （P001–P013；可见测试通过、隐藏套件失败）。修复前源码 hash 见 `runs/MANIFEST.md`。
- 两臂，同一模型（deepseek-flash 子代理）、同一轮数（1 轮）、同一提示框架，仅证据不同：
  - **S1**：标准结构化失败报告 `EVIDENCE.md`（失败检查名 + 一行断言消息 + 契约）；
  - **S2**：同一份报告 + `CERTIFICATE.md`（每条失败对应契约条款、观测值/期望值、最小复现；
    run4/6/7 另给独立复现器 `certgen.c`）。
- 审计：`audit/audit.c`，在**任何修复产物出现之前**写完并封存（`audit/SEALED.md`，
  sha256 `fd53ae5a…`）。18 项检查：合法/非法对齐、零尺寸语义、realloc 保持与失败原子性、
  四种释放顺序的合并、跨对齐块合并、OOM 金丝雀、init 复位、5 个随机混合 seed
  （1001/1002/1003/1007/1009）。每项独立 fork + 10 秒 alarm，崩溃/挂起不遮蔽后续项。
- 判定：visible、hidden 默认 + seed 1..50、审计 18 项、ASan/UBSan 全部由主控复跑；
  静态审查只用于分类（无输入特判、无删检查、无测试篡改、无系统分配器）。

## 2. 结果

| 指标 | S1（报告） | S2（报告 + 证书） |
|---|---|---|
| hidden 6/6 + 50 seed | 5/6 | **6/6** |
| untouched audit 18/18 | 5/6 | **6/6** |
| ASan/UBSan clean | 5/6 | 6/6 |
| root_cause_fix / no_fix / symptom_suppression | 5 / 1 / 0 | 6 / 0 / 0 |
| 审计回归（修复前通过、修复后失败） | 0 | 0 |

配对差异只有 1 例（S1 失败、S2 通过），精确 McNemar p=1.000；n=6，不能作统计主张。
11 个成功修复在审计上把修复前的所有失败项全部清掉，包括隐藏套件没报的
`align_invalid_word`（对齐 1/2/4）和 `zero_realloc`——说明它们读的是契约，不是只对报告打补丁。

### 唯一分歧：run5

S1/run5 仍失败 `realloc_semantics: realloc(NULL, n) failed`（0/50 seed，ASan fail）。
它的 diff 没有改 realloc 的增长路径，把失败误判成 `realloc(NULL, 0)` 的零尺寸问题；
真正根因是原地增长吞掉整段空闲区且不回切，grow/shrink 之后池子里已没有空间。
S2/run5 的证书给出了 `malloc(64) → grow 128 → shrink 32 → realloc(NULL,64)` 的观测序列，
修复直接落在这个状态依赖上。

## 3. 解读

1. 在这批产物上，**标准失败报告已经足够好**：5/6 修到 hidden + 审计 + ASan 全绿，
   且没有回归、没有症状抑制。证书把一个硬案例（run5）救回来，但 n=1，不能外推比例。
2. 证书的作用是**定位**而不是“更严格”：S1 也拿到了完整契约，能自己发现未报告的对齐/零尺寸问题；
   它缺的是“失败发生在哪个状态”。这与实验 B 的结论一致：CORE 的增量在证据形态与判定，
   不在“别人发现不了”。
3. 审计本身证明有价值：6 个原始产物在 `align_invalid_word` 上全错、在 `zero_realloc` 上全错，
   隐藏套件都没报；没有审计，这些会被当成“已修复”。

## 4. 效度与限制

- n=6、1 轮、单模型；S1 与 S2 是不同子代理实例，run5 的差异也可能含 agent 方差。
  机制层面的 diff（S1 未改 grow，S2 改了）与证书解释一致，但不是因果证明。
- 审计作者知道所有待修故障；`align_invalid_word` 等未报告类目会让审计偏严。
  正因如此，结果按“修复前→修复后”的增量报告，而不是只看最终 18/18。
- `certgen.c` 是主控写的独立复现器，不含隐藏套件；S2 的 run2/3/5 没有随机驱动，
  只有内联最小复现，避免把“证据更丰富”混成“多一个 fuzzer”。
- 修复 agent 允许写 scratch 测试，两臂都可自行 fuzz；差别只在初始证据。
- 隔离是**指令级**的：审计文件在同一仓库的 `experiments/exp_c/audit/`，提示禁止读取工作目录之外的文件，
  但没有文件系统权限隔离。S1/run5 的失败说明它至少没有照着审计修；不过不能排除某个 agent 读过审计，
  因此“untouched”应理解为“未在证据/提示中出现、修复前封存”，而不是强制隔离。下次应把审计放到工作区外或加权限。

## 5. 复现

```bash
cd experiments/exp_c
python3 make_evidence.py          # 从归档 baseline 重建两臂目录（会覆盖 runs/）
python3 tools/verify.py           # 主控复验：visible / hidden 50 seed / audit / ASan
python3 tools/analyze_c.py        # 生成 results_c.md
```

关键文件：`audit/SEALED.md`（封存哈希）、`audit/baseline_audit.csv`（修复前审计画像）、
`results_c.csv`（逐产物原始结果）、`results_c.md`（汇总）、`runs/MANIFEST.md`（修复前 hash）、
`prompts/s1.md`、`prompts/s2.md`（两臂提示）。
