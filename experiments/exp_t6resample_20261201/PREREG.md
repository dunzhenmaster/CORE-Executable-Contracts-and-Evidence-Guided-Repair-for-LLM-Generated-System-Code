# 预注册：T6 capability 重抽样（2026-12-01）

> 在看到任何新生成结果之前写定。

## 1. 问题

归档矩阵中 flash 的 T6 单格为 baseline 5/5、CORE round 0 4/5（唯一差异为 run4 的 `revocation_cascades`），是修正 T4 之后矩阵中**唯一**仍满足"契约臂低于基线"的格子。本批问：这个 4/5 是稳定属性，还是 n=5 下的一次抽样波动？

## 2. 关键前提：输入未变

T6 的任务文件与契约与 rq6 批次**逐位一致**（md5 对 `rq6/prereg_hashes.txt` 全部匹配，2026-12-01 核对）：

| 文件 | md5 |
|---|---|
| `own_case_capability/task/capability.h` | `c65d5401408b73cb2d2e722f0fc0da8a` |
| `own_case_capability/task/SPEC.md` | `f1d9c375e3359c19ee0ae31126af426e` |
| `own_case_capability/task/test_visible.c` | `70dcecb12d2791fc119ccb6ca2647f5d` |
| `rq6/contracts/capability.md` | `5e29c217cca8e0fa83436a36c08dc8b6` |

隐藏套件、探针、`requirements.md` 自 2026-10-16 未改动。**因此本批不修正任何输入**，只重抽样。

## 3. 设计

| 项 | 内容 |
|---|---|
| 因子 | `baseline`（三个任务文件）vs `core`（加 `contract.md`） |
| 每臂 n | 5 个独立上下文，run1..run5 |
| 模型 | `deepseek-flash`（会话模型，`Agent` 子代理） |
| 提示词 | 逐字 `rq6/prompts/baseline.md` / `rq6/prompts/core.md`，只替换 `{DIR}`/`{HDR}`/`{IMPL}` |
| 隔离 | 预建 `/tmp/t6resample_20261201/{arm}/run{k}/`；baseline 只放 `task/` 三件，core 另加 `contract.md` |
| 判定 | 与 `rq6/gate.sh` 同口径：visible PASS + hidden 6/6 + seeds 1..20 全清 + 探针（98 项）0 FAIL + ASan/UBSan 干净 |

**两臂都重抽**：本批没有输入变更，若只抽契约臂，无法区分"上次是偶发"与"当前模型快照在该任务上整体变差"。

## 4. 分析口径

- 主结果：每臂 `PASS`/5，与归档的 5/5（baseline）与 4/5（core round 0）并列报告。
- 两臂按 run 序号准配对，报告不一致对 b/c；n=5 仅描述性。
- **判定规则（先定）**：
  - 两臂均 5/5 → 归档的 4/5 视为 n=5 下的一次波动，T6 单格的"基线>契约"不再成立；
  - 契约臂再次出现 `revocation_cascades` 失败 → 记为可复现的实现顺序陷阱（边扫边清），并保留"基线已饱和"的天花板解释；
  - 只有契约臂系统性低于重抽后的基线 → 才需要重新审视该格的解释。
- 不做事后加 seed、不做选择性停止。

## 5. 复现

```bash
bash /tmp/t6resample_20261201/run_gate.sh
cat /tmp/t6resample_20261201/gate/results.csv
```
