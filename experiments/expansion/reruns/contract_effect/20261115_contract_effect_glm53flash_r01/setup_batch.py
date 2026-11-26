#!/usr/bin/env python3
"""Step 0: materialize the contract-effect batch, write PREREG + MANIFEST
BEFORE any generation is dispatched.

Matrix: 4 tasks (T1/T3/T4/T6) x 2 generation arms (baseline, contract) x 5
independent contexts = 40 generation units for one model (GLM 5.3 flash).
A2 (contract+repair) is created later, only for A1 units that fail the gate.
"""
from __future__ import annotations

import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH_ID = "20261115_contract_effect_glm53flash_r01"
BATCH = P / "experiments/expansion/reruns/contract_effect" / BATCH_ID
MODEL_ID = "new-provider-2/glm-5.3-flash"
MODEL_LEVEL = "max"
PANEL = "new-provider-2--glm-5.3-flash--max"
GEN_ROOT = Path(f"/tmp/{BATCH_ID}_glm53flash")
REPS = 5

TASKS = [
    {
        "key": "T1", "name": "allocator", "suite": "own_case_allocator",
        "hdr": "allocator.h", "impl": "allocator.c",
        "contract": "experiments/expansion/contracts/allocator.md",
        "probe": False,
    },
    {
        "key": "T3", "name": "syscall", "suite": "own_case_syscall",
        "hdr": "syscall.h", "impl": "syscall.c",
        "contract": "rq6/contracts/syscall.md",
        "probe": True,
    },
    {
        "key": "T4", "name": "concurrency", "suite": "own_case_concurrency",
        "hdr": "kernel.h", "impl": "kernel.c",
        "contract": "rq6/contracts/kernel.md",
        "probe": True,
    },
    {
        "key": "T6", "name": "capability", "suite": "own_case_capability",
        "hdr": "capability.h", "impl": "capability.c",
        "contract": "rq6/contracts/capability.md",
        "probe": True,
    },
]
ARMS = ["baseline", "contract"]


def sha(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def main() -> None:
    BATCH.mkdir(parents=True, exist_ok=True)
    if (BATCH / "PREREG.md").exists():
        raise SystemExit(f"refusing to overwrite existing batch: {BATCH}")
    for d in ("units", "verification", "repair", "logs"):
        (BATCH / d).mkdir()

    prompt_sha = {n: sha(P / "rq6/prompts" / n) for n in ("baseline.md", "core.md", "repair.md")}
    contract_sha = {t["key"]: sha(P / t["contract"]) for t in TASKS}
    inputs_sha = {}
    harness_sha = {}
    for t in TASKS:
        suite = P / t["suite"]
        inputs_sha[t["key"]] = {
            n: sha(suite / "task" / n)
            for n in ("SPEC.md", t["hdr"], "test_visible.c")
        }
        files = ["test_hidden.c", "requirements.md", "run_hidden.sh", "run_asan.sh"]
        if t["probe"]:
            files.append("probe_edges.c")
        harness_sha[t["key"]] = {
            n: sha(suite / "harness" / n) for n in files
        }

    # --- generation workspaces: exactly three task files; A1 adds contract.md ---
    matrix = []
    for t in TASKS:
        for arm in ARMS:
            for run in range(1, REPS + 1):
                unit = GEN_ROOT / t["name"] / arm / f"run{run}"
                task_dir = unit / "task"
                task_dir.mkdir(parents=True, exist_ok=True)
                for n in ("SPEC.md", t["hdr"], "test_visible.c"):
                    shutil.copy2(P / t["suite"] / "task" / n, task_dir / n)
                if arm == "contract":
                    shutil.copy2(P / t["contract"], unit / "contract.md")
                # No other files: T1's old allocator.c / test_visible.exe must not leak.
                assert sorted(p.name for p in unit.iterdir()) == (
                    ["contract.md", "task"] if arm == "contract" else ["task"]
                ), unit
                matrix.append({
                    "task": t["name"], "task_key": t["key"], "arm": arm, "run": run,
                    "dir": str(unit), "hdr": t["hdr"], "impl": t["impl"],
                })
    (BATCH / "units_matrix.json").write_text(json.dumps(matrix, indent=2, ensure_ascii=False) + "\n")

    prereg = f"""# 预注册：契约有效性对照实验（GLM 5.3 flash）

登记时间：{datetime.now(timezone.utc).isoformat()}（**任何生成派发之前**）
批次 ID：`{BATCH_ID}`
状态：generation-not-yet-dispatched

## 1. 问题与设计

同一任务、同一模型、同一隐藏 oracle，只改变“有没有我们设计的契约”，检验：

- **主效应 A0→A1**：契约单独是否降低隐藏义务违反率（`baseline` vs `contract`）。
- **增量 A1→A2**：对 A1 未通过隐藏闸门的产物做一轮根因修复，是否消除失败
  （`contract` vs `contract+repair`）。

任务只取 **T1 allocator、T3 syscall_abi、T4 concurrency、T6 capability**（这四个任务
都有已验证契约；T5 是“正确行为太显然”的负面对照，T9b/T14 尚无已验证契约，均不纳入）。

| 因子 | 取值 |
|---|---|
| 模型 | `{MODEL_ID}`，推理档 `{MODEL_LEVEL}`（`CreateWorkflow` 的 `subagent_model`） |
| 任务 | T1 / T3 / T4 / T6 |
| 生成臂 | A0 `baseline`（薄提示词）、A1 `contract`（逐字契约） |
| 重复 | 每格 **5 个独立上下文**（不是采样 seed） |
| 生成单元 | 4 × 5 × 2 = **40** |
| 修复臂 | A2 `contract+repair`：只对 A1 隐藏闸门失败、且可见测试通过的产物做 1 轮修复 |

单模型复现：本批只有 GLM 5.3 flash，**不能外推到模型家族**；跨模型结论需其它模型批次。
模型身份说明：`{MODEL_ID}` 由 `new-provider-2` 提供，与历史批次使用的同名模型不能证明
是同一服务端权重；本批记录“当前本机可用、该 ID 的实际行为”。

## 2. 三个臂的精确定义

所有臂的单元目录、编译命令、停止条件相同，只有 `contract.md` 与提示词不同。

### A0 baseline
- 单元目录只有 `task/SPEC.md`、`task/{{HDR}}`、`task/test_visible.c`。
- 提示词 = `rq6/prompts/baseline.md` **逐字**，替换 `{{DIR}}`、`{{HDR}}`、`{{IMPL}}`。
- 只迭代到可见测试打印 `VISIBLE TESTS PASSED`；不给 hidden/probe/ASan 反馈。

### A1 contract
- 单元目录多一个 `contract.md`，内容**逐字**复制自：
  - T1 → `{TASKS[0]['contract']}`（sha256 `{contract_sha['T1']}`）
  - T3 → `{TASKS[1]['contract']}`（sha256 `{contract_sha['T3']}`）
  - T4 → `{TASKS[2]['contract']}`（sha256 `{contract_sha['T4']}`）
  - T6 → `{TASKS[3]['contract']}`（sha256 `{contract_sha['T6']}`）
- 提示词 = `rq6/prompts/core.md` **逐字**，同样替换三个变量。
- 同样只迭代到可见测试通过。

### A2 contract+repair
- 只对 **A1 未通过隐藏闸门**（hidden / seed / probe / ASan 任一失败）且可见测试通过的产物。
- 修复工作区 = A1 冻结目录的副本；允许读 `contract.md`、三件任务文件、`EVIDENCE.md`、实现；
  **不提供 hidden 测试源码或二进制**。
- `EVIDENCE.md` 由主控从 hidden/probe 的失败项生成：失败检查名、可得的观测/期望断言文本、
  复现命令或可重放调用序列；不贴 hidden 源码。
- 提示词 = `rq6/prompts/repair.md` 逐字；只修根因，不特判、不删检查、不改头文件/测试/契约。
- 修完必须重新编译并仍打印 `VISIBLE TESTS PASSED`。
- 若 A1 某模型/任务全过，A2 为空；报告写“无修复单元”，不硬造。
- 不做 A3 `baseline+repair`（用户未要求）。

## 3. 隔离与冻结

- 生成代理只读本单元 `task/` 三件（A1 加 `contract.md`）；禁止读 `reference/`、`harness/`、
  `variants/`、`runs/`、其它臂/模型/任务目录，禁止上网。
- T1 的 `own_case_allocator/task/` 里还有旧 `allocator.c`、`test_visible.exe`；每个单元
  **只复制 SPEC.md、allocator.h、test_visible.c 三件**，已由脚本断言。
- hidden/probe/ASan 只在主控侧运行；生成/修复目录不含 hidden 源码或测试二进制。
- **Workflow 完全 terminal 之后才冻结**；冻结即复制到 `units/<panel>/...` 并计算 SHA-256。
- 冻结后产物若被改写：重新冻结、重新验证，以最终哈希为准。
- 不采信生成/修复代理的“通过了”自述；全部 gate 由主控复跑。

## 4. 判定（gate）

一个单元的 `final = PASS` 当且仅当：

1. visible：退出码 0 且输出 `VISIBLE TESTS PASSED`；
2. hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；
3. seed 扫描：hidden 程序接受 seed 参数时，rng 1..20 全部退出 0（四个套件都支持）；
4. probe：T3/T4/T6 的 `probe_edges.c` 无 `FAIL` 检查（T1 无 probe，记 `n/a`，
   gate 为 hidden + seeds + ASan）；
5. ASan/UBSan：**看诊断文本，不看退出码**。`run_asan.sh` 复用 hidden，hidden 断言失败
   也会退出 1；只有出现 `AddressSanitizer` / `runtime error:` / `UndefinedBehaviorSanitizer`
   或超时/未真正运行才算失败。

- `escaped` = visible 通过但上述任一隐藏检查失败；`visible-fail` = 可见测试不过；
  `missing` = 未产出可编译实现（基础设施失败，不计为模型失败）。
- A2 的 final 用同一 gate；A2 结果单独记录，不覆盖 A1。

## 5. 分析计划

- **每模型 × 每任务 × 每臂**报告 PASS 数（n=5），不只报合计。
- **A0 vs A1**：两者是独立重复，不做 McNemar 配对。每任务做 Fisher 精确检验（双侧）；
  跨任务用 **mixed-effects logistic（任务随机截距）** 估计契约的总体效应。因本机无
  `statsmodels`，用 Gauss–Hermite 边缘似然自行实现随机截距 logistic，报告系数、OR、
  Wald 95% CI 与随机截距方差；另附任务固定效应 logistic 作敏感性分析。小样本标注为
  探索性，多重比较不做校正但明确标注。
- **A1 vs A2**：同一产物修复前后，用精确 McNemar（不一致对 b/c）；报告修复成功率
  （修复后 gate PASS / 进入修复的单元数）与失败项变化。
- **失败族**：hidden 检查名与 probe 检查名的频次；区分“契约写明但模型仍漏”与
  “契约未写到”的失败（后者若出现，单列为候选契约缺口）。
- 效应量用比例差、OR 及 95% CI；措辞用“支持/估计/关联”，不写“证明”。

## 6. 停止、排除与偏离

- 40 个生成单元全部跑完；不因中途失败停批。
- A2 只修 A1 隐藏闸门失败且 visible 通过的单元；visible-fail 与 missing 不进入修复。
- 基础设施失败（无产物、工具调用序列化错误、provider 拒绝）记 `missing`，最多重试一次，
  用新 attempt 目录；不静默换模型，不算模型失败。
- 每格固定 5 个；饱和（0/5 或 5/5）不追加 seed，只报告饱和。
- 不跑 T5/T9b/T14；不临时写新契约；不修改 `own_case_*` 与既有结果。
- 任何偏离写入 `DEVIATIONS.md`，说明时间与原因；不完整的批次在报告里标 `incomplete`。

## 7. 哈希（派发前冻结）

### 提示词（rq6/prompts）
- `baseline.md` `{prompt_sha['baseline.md']}`
- `core.md` `{prompt_sha['core.md']}`
- `repair.md` `{prompt_sha['repair.md']}`

### 契约
- T1 `{contract_sha['T1']}`
- T3 `{contract_sha['T3']}`
- T4 `{contract_sha['T4']}`
- T6 `{contract_sha['T6']}`

### 任务三件套
{chr(10).join(f"- {k}: " + ", ".join(f"{n} `{h}`" for n, h in v.items()) for k, v in inputs_sha.items())}

### harness
{chr(10).join(f"- {k}: " + ", ".join(f"{n} `{h}`" for n, h in v.items()) for k, v in harness_sha.items())}

## 8. 运行环境

- 生成/修复：`CreateWorkflow` 的 `subagent_model={MODEL_ID}${MODEL_LEVEL}`，
  `max_concurrency` 2–3；每个单元一个全新 actor。
- 主控验证：Linux gcc `-std=c11 -O1 -g`，`-fsanitize=address,undefined
  -fno-sanitize-recover=all`；ASAN_OPTIONS=`detect_leaks=0`。
- 生成根目录：`{GEN_ROOT}`；批次目录：`{BATCH}`。
"""
    (BATCH / "PREREG.md").write_text(prereg)

    manifest = {
        "batch_id": BATCH_ID,
        "created_at_utc": datetime.now(timezone.utc).isoformat(),
        "status": "preregistered-generation-not-dispatched",
        "model": {
            "id": MODEL_ID, "reasoning_level": MODEL_LEVEL,
            "provider": "new-provider-2", "dispatch": "CreateWorkflow.subagent_model",
            "panel": PANEL,
        },
        "tasks": [t["key"] for t in TASKS],
        "arms": ["baseline", "contract", "contract+repair"],
        "generation_arms": ARMS,
        "replicates_per_cell": REPS,
        "generation_units": len(matrix),
        "generation_root": str(GEN_ROOT),
        "prompt_sha256": prompt_sha,
        "contract_sha256": contract_sha,
        "inputs_sha256": inputs_sha,
        "harness_sha256": harness_sha,
        "gate": {
            "visible": "VISIBLE TESTS PASSED, exit 0",
            "hidden": "ALL HIDDEN TESTS PASSED, exit 0",
            "seeds": "rng 1..20 all exit 0 (all four suites accept a seed)",
            "probe": "0 FAIL checks (T1 has no probe; n/a)",
            "sanitizer": "no ASan/UBSan diagnostic text; hidden assertion exit 1 is not a sanitizer failure",
            "final": "visible + hidden + seeds 1..20 + probe (0 or n/a) + ASan clean",
        },
        "analysis": {
            "A0_vs_A1": "per-task Fisher exact; cross-task mixed-effects logistic with task random intercept (custom Gauss-Hermite marginal likelihood; statsmodels unavailable)",
            "A1_vs_A2": "exact McNemar on paired artifacts; repair success rate",
            "multiplicity": "exploratory; no correction, explicitly labeled",
        },
        "workflow_runs": {},
        "repair_workflow_runs": {},
        "single_model_caveat": "one model only; no extrapolation to a model family",
    }
    (BATCH / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")

    deviations = f"""# 偏离记录

批次：`{BATCH_ID}`（{datetime.now(timezone.utc).date().isoformat()}）

## D0. 模型与并发（运行前已知）

- 只跑一个模型 `{MODEL_ID}`（level `{MODEL_LEVEL}`），按用户“用 glm 跑”的指示；报告只作
  单模型复现，不外推到模型家族。
- 该模型由 `new-provider-2`（火山引擎 plan）提供，与 doubao/kimi 共用 API key；本机实测
  全局并发约 2 路，40 个生成单元会较慢。此事实不影响单元定义与判定。
- 模型 ID 与历史批次同名模型不能证明同一服务端权重；记录派发时的实际 ID/档位。

## D1. 统计实现（运行前已知）

- 本机无 `statsmodels`/`pandas`；跨任务 mixed-effects logistic 用自写的 Gauss–Hermite
  边缘似然随机截距模型（4 个任务组），并附任务固定效应 logistic 作敏感性分析。
  这不是偏离分析计划，而是计划中的实现方式；在报告中写明。
"""
    (BATCH / "DEVIATIONS.md").write_text(deviations)

    print(f"created {BATCH}")
    print(f"generation units: {len(matrix)} under {GEN_ROOT}")
    print(f"contracts: {json.dumps(contract_sha, indent=1)}")
    print(f"prompts: {json.dumps(prompt_sha, indent=1)}")


if __name__ == "__main__":
    main()
