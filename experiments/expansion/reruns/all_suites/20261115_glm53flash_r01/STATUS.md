# 批次状态（2026-11-15 16:45）

- 批次：`20261115_glm53flash_r01`，15 套件 × 5 重复 = 75 单元。
- 模型：`new-provider-2/glm-5.3-flash$max`（火山引擎 plan，与 doubao/kimi 共用 API key）。
- 生成 run：`dwfrun-40afbb7d-62fa-4d57-a60d-ca8ed9db0414`（supersedes `dwfrun-f339934b`）。
- 并发：该 provider 全局约 2 路（`max_concurrency` 被运行器压到 2；拆成多 run 实测不加速）。
- 进度：impl 3/75，visible gate 1/75。首个完成单元 T1_allocator/replicate-02：
  visible PASS，hidden 仅 `edge_cases`（`malloc(0)` 未返回 NULL）失败 → escaped。
- 后台：`watch_verify.py` 随 gate 落盘增量复验，结果写 `verification/<suite>/<rep>/report.json`。
- 正对照：15/15 参考实现在 visible/hidden/seed/probe/ASan 全绿。

## 恢复/收口步骤

1. 等生成 run 完成（会发通知）；或检查
   `find units -name gate_visible.json | wc -l` 是否到 75。
2. `python3 verify_batch.py` → 全量复验并写 `results.csv`（含 controls）。
3. `python3 analyze_rerun.py` → `SUMMARY.md`。
4. 依据 `SUMMARY.md` 写 `REPORT.md`（逐套件 escaped/clean、失败项、与历史 baseline 对比、
   模型身份与并发偏离）。
5. 若个单元 visible-fail / 无产物：按 PREREG 记为 infra/visible-fail，不纳入 escaped 分母；
   必要时只对缺失单元补跑。

## 注意

- 不要重复启动 GLM 全套件 workflow：共享 provider 只有 ~2 路，重复 run 会互相饥饿。
- T1 的 `task/` 三件套不含旧 `allocator.c`；单元目录里只有生成代理写的实现。
