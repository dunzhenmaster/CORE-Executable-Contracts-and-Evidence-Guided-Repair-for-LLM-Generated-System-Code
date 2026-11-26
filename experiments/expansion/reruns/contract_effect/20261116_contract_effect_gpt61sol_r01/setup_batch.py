#!/usr/bin/env python3
"""Step 0 for the GPT-family contract-effect batch.

Cells already produced by the other agent (gpt-6-astra) are REUSED:
  - T1 baseline replicate-01, T1 contract replicate-01, T3 baseline replicate-01
Everything else (37 units) is generated fresh with gpt-6.1-sol.

Per the user's instruction, all GPT-family models count as one "GPT" panel;
the per-unit `source` field records which model actually produced the file.
"""
from __future__ import annotations

import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH_ID = "20261116_contract_effect_gpt61sol_r01"
BATCH = P / "experiments/expansion/reruns/contract_effect" / BATCH_ID
SOL_MODEL = "openai/gpt-6.1-sol"
SOL_LEVEL = "enabled"          # gpt-6.1-sol has ONLY disabled/enabled levels
GEN_ROOT = Path(f"/tmp/{BATCH_ID}")
REPS = 5

TASKS = [
    {"key": "T1", "name": "allocator", "suite": "own_case_allocator",
     "hdr": "allocator.h", "impl": "allocator.c",
     "contract": "experiments/expansion/contracts/allocator.md", "probe": False},
    {"key": "T3", "name": "syscall", "suite": "own_case_syscall",
     "hdr": "syscall.h", "impl": "syscall.c",
     "contract": "rq6/contracts/syscall.md", "probe": True},
    {"key": "T4", "name": "concurrency", "suite": "own_case_concurrency",
     "hdr": "kernel.h", "impl": "kernel.c",
     "contract": "rq6/contracts/kernel.md", "probe": True},
    {"key": "T6", "name": "capability", "suite": "own_case_capability",
     "hdr": "capability.h", "impl": "capability.c",
     "contract": "rq6/contracts/capability.md", "probe": True},
]

# Other agent's gpt-6-astra artifacts, to be reused (not regenerated).
ASTRA_ROOT = P / "experiments/expansion/reruns/contract_effect_gpt_r01/units/gpt-6-astra"
ASTRA_REUSE = {
    # (task, arm, run) -> (path to impl, workspace dir for audit records)
    ("allocator", "baseline", 1): (
        ASTRA_ROOT / "T1/baseline/replicate-01/allocator.c",
        Path("/tmp/contract_effect_gpt_r01_T1_baseline_replicate01")),
    ("allocator", "contract", 1): (
        ASTRA_ROOT / "T1/contract/replicate-01/allocator.c",
        Path("/tmp/contract_effect_gpt_r01_T1_contract_replicate-01_20261116085031")),
    ("syscall", "baseline", 1): (
        ASTRA_ROOT / "T3/baseline/replicate-01/syscall.c",
        Path("/tmp/contract_effect_gpt_t3_baseline_r01")),
}


def sha(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def main() -> int:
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
        inputs_sha[t["key"]] = {n: sha(suite / "task" / n)
                                for n in ("SPEC.md", t["hdr"], "test_visible.c")}
        files = ["test_hidden.c", "requirements.md", "run_hidden.sh", "run_asan.sh"]
        if t["probe"]:
            files.append("probe_edges.c")
        harness_sha[t["key"]] = {n: sha(suite / "harness" / n) for n in files}

    matrix = []
    missing = 0
    for t in TASKS:
        for arm in ("baseline", "contract"):
            for run in range(1, REPS + 1):
                key = (t["name"], arm, run)
                if key in ASTRA_REUSE:
                    src, ws = ASTRA_REUSE[key]
                    matrix.append({
                        "task": t["name"], "task_key": t["key"], "arm": arm, "run": run,
                        "hdr": t["hdr"], "impl": t["impl"],
                        "source": "gpt-6-astra-reused",
                        "gen_model": "openai/gpt-6-astra",
                        "src_path": str(src), "dir": "",
                        "workspace_notes": (
                            "other agent workspace; T1 baseline lacks SPEC.md, "
                            "T1 contract used allocator.md (identical to contract)"
                            if t["name"] == "allocator" else "other agent workspace; clean"),
                    })
                    continue
                missing += 1
                unit = GEN_ROOT / t["name"] / arm / f"run{run}"
                task_dir = unit / "task"
                task_dir.mkdir(parents=True, exist_ok=True)
                for n in ("SPEC.md", t["hdr"], "test_visible.c"):
                    shutil.copy2(P / t["suite"] / "task" / n, task_dir / n)
                if arm == "contract":
                    shutil.copy2(P / t["contract"], unit / "contract.md")
                assert sorted(p.name for p in unit.iterdir()) == (
                    ["contract.md", "task"] if arm == "contract" else ["task"]), unit
                matrix.append({
                    "task": t["name"], "task_key": t["key"], "arm": arm, "run": run,
                    "hdr": t["hdr"], "impl": t["impl"],
                    "source": "gpt-6.1-sol-generated",
                    "gen_model": f"{SOL_MODEL}${SOL_LEVEL}",
                    "src_path": str(unit), "dir": str(unit),
                    "workspace_notes": "",
                })
    (BATCH / "units_matrix.json").write_text(json.dumps(matrix, indent=2, ensure_ascii=False) + "\n")
    assert missing == 37, missing

    prereg = f"""# 预注册：契约有效性对照实验（GPT 家族面板：gpt-6.1-sol + 3 个 astra 复用）

登记时间：{datetime.now(timezone.utc).isoformat()}（**任何新生成派发之前**）
批次 ID：`{BATCH_ID}`
状态：generation-not-yet-dispatched

## 0. 模型配置（关键说明）

- 新生成模型：**`{SOL_MODEL}`**。该模型在 `ListModels` 中只有 `disabled/enabled` 两个推理档，
  **没有 high 档**。用户要求“思考深度开到 high 以节省成本”，但协议禁止填写不存在的档位、
  禁止静默替换；因此本批按该模型**唯一可用档 `enabled`** 派发，并在本预注册与最终报告中
  把这一事实作为偏离写明。`enabled` 即该模型默认档。
- 面板口径（用户 2026-11-16 指示）：**GPT 家族一律视为同一个 GPT 模型面板**，不区分
  astra / sol。
- 复用：其他 agent 已用 `gpt-6-astra` 生成的 3 个单元直接并入本面板：
  - T1 baseline replicate-01
  - T1 contract replicate-01
  - T3 baseline replicate-01
  这些单元**不重新生成**；主控用本批次 gate 独立复验（不采信任何自述/旧结果），
  若复验失败则按后续补救（见 §6）。
- 其余 **37 个单元**（T1 baseline r2–r5、T1 contract r2–r5、T3 baseline r2–r5、
  T3 contract r1–r5、T4 全部 10 个、T6 全部 10 个）由 `{SOL_MODEL}$${SOL_LEVEL}` 新生成。

## 1. 问题与设计

与 `20261115_contract_effect_glm53flash_r01` 同一问题：同一任务、同一模型（家族）、同一
隐藏 oracle，只改变“有没有契约”，检验：
- A0→A1：契约单独是否降低隐藏义务违反率（baseline vs contract）。
- A1→A2：对 A1 隐藏闸门失败的产物做一轮根因修复的增量（contract vs contract+repair）。

任务只取 **T1/T3/T4/T6**（有已验证契约）。不会临时写新契约、不跑 T5/T9b/T14。

## 2. 三个臂（与 GLM 批次一致）

### A0 baseline
- 单元目录只有 `task/SPEC.md`、`task/{{HDR}}`、`task/test_visible.c`；提示词
  `rq6/prompts/baseline.md` 逐字替换 `{{DIR}}`/`{{HDR}}`/`{{IMPL}}`；只迭代到
  `VISIBLE TESTS PASSED`；不给 hidden 反馈。

### A1 contract
- 多一个 `contract.md`，内容**逐字**复制（哈希见 §7）；提示词 `rq6/prompts/core.md` 逐字。

### A2 contract+repair
- 只修 A1 visible 通过且隐藏闸门失败的产物；`EVIDENCE.md` 由主控生成（检查名、
  观测/期望、复现要点，不含 hidden 源码）；提示词 `rq6/prompts/repair.md` 逐字；
  只修根因、一轮；修完必须仍 `VISIBLE TESTS PASSED`。
- A2 的修复模型 = `{SOL_MODEL}$${SOL_LEVEL}`（与多数新生成单元一致）。

## 3. 隔离与冻结

- 生成代理只读本单元 `task/` 三件（A1 加 `contract.md`）；不得读 `reference/`、`harness/`、
  `variants/`、`runs/` 或其它单元，不得上网。
- T1 的 `own_case_allocator/task/` 里的旧 `allocator.c`/`test_visible.exe` 不复制。
- hidden/probe/ASan 只在主控侧运行。
- **workflow 完全 terminal 后才冻结**；只有 workflow 只回传“路径 + 可见末行”，
  不再写实现（本批生成脚本不写文件，只读产物路径并收集报告，最大限度避免迟写）。
- 冻结即复制到 `units/gpt-family/...` 并计算 SHA-256；astra 复用单元从原冻结目录复制
  （已 hash 一致）。

## 4. 判定（gate）

`final = PASS` 当且仅当：
1. visible：exit 0 且 `VISIBLE TESTS PASSED`；
2. hidden：exit 0 且 `ALL HIDDEN TESTS PASSED`；
3. seed 扫描：rng 1..20 全部 exit 0（四套件都接受 seed）；
4. probe：T3/T4/T6 `probe_edges.c` 无 `FAIL` 检查（T1 无 probe，记 n/a）；
5. ASan/UBSan：**看诊断文本不看退出码**（`run_asan.sh` 复用 hidden，hidden 断言失败
   退出 1 不算 sanitizer 失败）。

`escaped` = visible 过但任一隐藏检查失败；`visible-fail` = 可见测试不过；`missing` =
基础设施失败（不计为模型失败，最多重试一次）。

## 5. 分析计划

- 每任务 × 臂 PASS 数（n=5）；A0 vs A1 独立重复 → 每任务 Fisher exact + 合并 Fisher、
  跨任务高斯-埃尔米特随机截距 logistic（与 GLM 批次同一自写实现，statsmodels 不可用）、
  任务固定效应敏感性分析（完全分离时不报 OR）。
- A1 vs A2：同一产物修复前后，精确 McNemar；修复成功率。
- 失败族频次；区分“契约写明但模型仍漏”与“契约未写到”。效应量 OR + Wilson CI。
- 因 GPT 面板混有两个模型：主分析以“面板”为单位（用户口径），并附按来源模型
  （astra 3 单元 vs sol 37 单元）的分层描述，不做模型间统计推断。

## 6. 停止、排除与偏离

- 37 个新单元全部跑完；不因中途失败停批。
- 每格固定 5 个；0/5 或 5/5 饱和不追加。
- 与“契约口径不一致”的失败不会写进产物缺陷；若多个产物一致读错同一约定，先查契约。
- 任何偏离写入 `DEVIATIONS.md`（时间+原因）；批次不完整则在报告标 `incomplete`。

## 7. 哈希（派发前）

### 提示词（rq6/prompts）
- baseline.md `{prompt_sha['baseline.md']}`
- core.md `{prompt_sha['core.md']}`
- repair.md `{prompt_sha['repair.md']}`

### 契约
- T1 `{contract_sha['T1']}`
- T3 `{contract_sha['T3']}`
- T4 `{contract_sha['T4']}`
- T6 `{contract_sha['T6']}`

### 任务三件套 / harness（逐文件见 MANIFEST.json；此处摘要）
{chr(10).join(f"- {k}: " + ", ".join(f"{n} `{h}`" for n, h in v.items()) for k, v in inputs_sha.items())}
{chr(10).join(f"- {k} harness: " + ", ".join(f"{n} `{h}`" for n, h in v.items()) for k, v in harness_sha.items())}

## 8. 运行环境

- 生成/修复：`CreateWorkflow` 的 `subagent_model={SOL_MODEL}${SOL_LEVEL}`，
  `max_concurrency` 2–3；每个单元一个全新 actor。
- 主控验证：Linux gcc `-std=c11 -O1 -g`，ASan/UBSan `-fno-sanitize-recover=all`，
  ASAN_OPTIONS=detect_leaks=0。
- 批次目录：`{BATCH}`；新生成根目录：`{GEN_ROOT}`。
"""
    (BATCH / "PREREG.md").write_text(prereg)

    manifest = {
        "batch_id": BATCH_ID,
        "created_at_utc": datetime.now(timezone.utc).isoformat(),
        "status": "preregistered-generation-not-dispatched",
        "panel": {
            "name": "gpt-family",  # user: GPT 家族一律视为 GPT 模型
            "units_total": 40,
            "sources": {
                "gpt-6-astra-reused": 3,
                f"{SOL_MODEL}-generated": 37,
            },
        },
        "new_generation_model": {
            "id": SOL_MODEL, "requested_level_by_user": "high",
            "available_levels": ["disabled", "enabled"],
            "dispatched_level": SOL_LEVEL,
            "note": "gpt-6.1-sol has no 'high' level; dispatched at the only enabled level. "
                    "Recorded as D1 in DEVIATIONS.md.",
        },
        "tasks": [t["key"] for t in TASKS],
        "arms": ["baseline", "contract", "contract+repair"],
        "replicates_per_cell": REPS,
        "new_generation_units": 37,
        "reused_units": 3,
        "generation_root": str(GEN_ROOT),
        "prompt_sha256": prompt_sha,
        "contract_sha256": contract_sha,
        "inputs_sha256": inputs_sha,
        "harness_sha256": harness_sha,
        "gate": {
            "visible": "VISIBLE TESTS PASSED, exit 0",
            "hidden": "ALL HIDDEN TESTS PASSED, exit 0",
            "seeds": "rng 1..20 all exit 0",
            "probe": "0 FAIL checks (T1 n/a)",
            "sanitizer": "diagnostic text judged; hidden assertion exit 1 is not a sanitizer failure",
        },
        "analysis": {
            "A0_vs_A1": "per-task Fisher exact + pooled Fisher + mixed-effects logistic (task random intercept, custom Gauss-Hermite)",
            "A1_vs_A2": "exact McNemar, paired artifacts",
            "multiplicity": "exploratory; no correction, labeled",
        },
        "workflow_runs": {},
        "repair_workflow_runs": {},
    }
    (BATCH / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")

    deviations = f"""# 偏离记录

批次：`{BATCH_ID}`（{datetime.now(timezone.utc).date().isoformat()}）

## D1. 用户要求 high 档，但 gpt-6.1-sol 没有 high 档（运行前已知）

- 用户要求“思考深度开到 high”。`ListModels` 显示 `{SOL_MODEL}` 只有
  `disabled/enabled` 两档（默认 `enabled`），**不存在 `high`**。
- 协议要求不能填不存在的档位、不能静默替换；本批按唯一可用档 **`enabled`** 派发，
  并在此明示。成本控制目标（相对 max 档）因此按模型事实自动成立。

## D2. GPT 家族面板口径（用户 2026-11-16 指示）

- 用户指示“只要是 GPT 家族都视为 GPT 模型，别管 astra 还是 sol”。
  本批把其他 agent 的 3 个 `gpt-6-astra` 产物并入同一 GPT 面板，不重新生成；
  逐单元 `source` 字段记录真实来源模型，分层描述两个子来源，不做模型间统计推断。

## D3. 复用单元的协议偏差（其他 agent 的批次，运行前发现）

- T1 baseline replicate-01 工作区**没有 SPEC.md**（只有 allocator.h、test_visible.c、
  build_visible.cmd），且 agent 自行创建了 `extra_test.c`、`visible_check`、`visible_san`
  等额外文件——违反“只读三件、不要创建额外测试文件”的协议。
- T1 contract replicate-01 的契约文件名为 `allocator.md`（内容 sha 与
  `experiments/expansion/contracts/allocator.md` **逐字节一致**）；工作区有 `selftest.c`。
- 影响：这些偏差属于**其他 agent 的流程偏差**，不改变“薄提示词 + 契约”的杠杆变量
  （T1 baseline 仍只看到头文件与可见测试；契约内容正确）。本批复用时**重新按本批次
  四道 gate 独立复验**，不采信其自述或旧结果；这些单元在结果表中标 `source=gpt-6-astra-reused`
  并附此偏离编号。

## D4. 其他 GPT 批次的工作区未发现 hidden/参考泄漏

- 对三个复用工作区做审计：未发现 `hidden`/`probe`/`reference`/`variants`/`requirements.md`
  等泄漏文件。T3 baseline 工作区含 `task/visible_test` 二进制（agent 自己编译的可见测试），
  不是隐藏闸门。

## D5. T3 契约存在重复的 18a 行（既有文本）

- `rq6/contracts/syscall.md` 的 18a 出现两次；按“逐字复制”要求原样保留。
"""
    (BATCH / "DEVIATIONS.md").write_text(deviations)

    print(f"created {BATCH}")
    print(f"new sol units: {missing} (expect 37)")
    print(f"reused astra units: {len(ASTRA_REUSE)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())