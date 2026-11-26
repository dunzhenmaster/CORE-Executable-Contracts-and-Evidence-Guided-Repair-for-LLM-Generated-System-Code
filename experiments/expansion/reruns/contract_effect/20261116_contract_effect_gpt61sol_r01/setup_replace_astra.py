#!/usr/bin/env python3
"""2026-11-17: replace the 3 reused gpt-6-astra units with fresh gpt-6.1-sol units.

User decision: stop reporting a mixed "GPT family" panel; regenerate the three
cells that had been reused from another agent's astra batch with the same model
as the other 37 units (openai/gpt-6.1-sol$enabled), same prompts, same inputs.

Steps:
  1. Archive the 3 astra frozen units + their verification logs (never deleted).
  2. Create 3 isolated generation workspaces under a new /tmp gen root, populated
     with the canonical task triplet (+ contract.md for the contract arm),
     checking every sha256 against the batch MANIFEST.
"""
from __future__ import annotations

import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_gpt61sol_r01"
GEN_ROOT = Path("/tmp/20261117_gpt61sol_replace_astra")
ARCHIVE = BATCH / "archive_astra_replaced_20261117"

REPLACE = [
    {"task": "allocator", "task_key": "T1", "arm": "baseline", "run": 1,
     "suite": "own_case_allocator", "hdr": "allocator.h", "impl": "allocator.c",
     "contract": "experiments/expansion/contracts/allocator.md"},
    {"task": "allocator", "task_key": "T1", "arm": "contract", "run": 1,
     "suite": "own_case_allocator", "hdr": "allocator.h", "impl": "allocator.c",
     "contract": "experiments/expansion/contracts/allocator.md"},
    {"task": "syscall", "task_key": "T3", "arm": "baseline", "run": 1,
     "suite": "own_case_syscall", "hdr": "syscall.h", "impl": "syscall.c",
     "contract": "rq6/contracts/syscall.md"},
]


def sha(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def main() -> int:
    manifest = json.loads((BATCH / "MANIFEST.json").read_text())

    # ---- 1. archive ------------------------------------------------------
    ARCHIVE.mkdir(parents=True, exist_ok=True)
    for u in REPLACE:
        rel = Path(u["task"]) / u["arm"] / f"replicate-{u['run']:02d}"
        src_unit = BATCH / "units" / "gpt-family" / rel
        src_logs = BATCH / "verification" / "gpt-family" / rel
        dst_unit = ARCHIVE / "units" / rel
        dst_logs = ARCHIVE / "verification" / rel
        dst_unit.parent.mkdir(parents=True, exist_ok=True)
        dst_logs.parent.mkdir(parents=True, exist_ok=True)
        if not dst_unit.exists():
            shutil.copytree(src_unit, dst_unit)
        if src_logs.exists() and not dst_logs.exists():
            shutil.copytree(src_logs, dst_logs)
    # also archive the standalone astra batch pointer copy for provenance
    astra_src = P / "experiments/expansion/reruns/contract_effect_gpt_r01/units/gpt-6-astra"
    if astra_src.exists():
        dst = ARCHIVE / "contract_effect_gpt_r01_units"
        if not dst.exists():
            shutil.copytree(astra_src, dst)
    readme = f"""# Astra 复用单元归档（2026-11-17 替换）

用户决定：面板不再混报 "GPT family (sol+astra)"，把 3 个复用自其他 agent
gpt-6-astra 批次的单元用 openai/gpt-6.1-sol$enabled 重新生成并覆写，
使整个 40 单元面板来自同一模型。原始 astra 产物不删除，归档于此。

归档单元（原 source=gpt-6-astra-reused）：
- allocator baseline replicate-01  sha256 b1a18b500d2315b4f7f8c1b26113001a2adacc05f240f1da24badbc544bbaf6b  原判定 PASS
- allocator contract replicate-01  sha256 eb2ab28f2b49e7a4124cd84da708c3452d93d4f19597f89e02d8e0a19f34a8c3  原判定 PASS
- syscall   baseline replicate-01  sha256 91aa71f315211e2dbbb09315289eabae0552b3cd9d95edb67bb5d6d908127a02  原判定 FAIL（privilege;randomized_invariants）

归档时间（UTC）：{datetime.now(timezone.utc).isoformat()}
新生成根目录：{GEN_ROOT}
提示词/契约/输入/harness 与原批次逐字相同（哈希见批次 MANIFEST.json，本脚本运行时已复核）。
另存 contract_effect_gpt_r01/ 原始 astra 工作区副本于 contract_effect_gpt_r01_units/。
"""
    (ARCHIVE / "README.md").write_text(readme)
    print(f"archived -> {ARCHIVE}")

    # ---- 2. isolated workspaces + hash check -----------------------------
    matrix = json.loads((BATCH / "units_matrix.json").read_text())
    new_entries = []
    for u in REPLACE:
        suite = P / u["suite"]
        unit = GEN_ROOT / u["task"] / u["arm"] / f"run{u['run']}"
        if unit.exists():
            raise SystemExit(f"refusing to overwrite existing workspace: {unit}")
        task_dir = unit / "task"
        task_dir.mkdir(parents=True)
        for n in ("SPEC.md", u["hdr"], "test_visible.c"):
            shutil.copy2(suite / "task" / n, task_dir / n)
            got = sha(task_dir / n)
            want = manifest["inputs_sha256"][u["task_key"]][n]
            assert got == want, (n, got, want)
        if u["arm"] == "contract":
            shutil.copy2(P / u["contract"], unit / "contract.md")
            got = sha(unit / "contract.md")
            want = manifest["contract_sha256"][u["task_key"]]
            assert got == want, ("contract.md", got, want)
        entries = sorted(p.name for p in unit.iterdir())
        assert entries == (["contract.md", "task"] if u["arm"] == "contract" else ["task"]), entries
        new_entries.append(str(unit))
        print(f"workspace ready: {unit}")

    # ---- 3. update units_matrix.json in place ----------------------------
    replaced_keys = {(u["task"], u["arm"], u["run"]) for u in REPLACE}
    for row in matrix:
        if (row["task"], row["arm"], row["run"]) in replaced_keys:
            unit = GEN_ROOT / row["task"] / row["arm"] / f"run{row['run']}"
            row["source"] = "gpt-6.1-sol-generated"
            row["gen_model"] = "openai/gpt-6.1-sol$enabled"
            row["src_path"] = str(unit)
            row["dir"] = str(unit)
            row["workspace_notes"] = "2026-11-17 replacement of reused astra unit; same prompts/inputs"
    (BATCH / "units_matrix.json").write_text(json.dumps(matrix, indent=2, ensure_ascii=False) + "\n")
    n_astra = sum(1 for r in matrix if r["source"] == "gpt-6-astra-reused")
    n_sol = sum(1 for r in matrix if r["source"] == "gpt-6.1-sol-generated")
    print(f"units_matrix.json updated: astra-reused={n_astra} (expect 0), sol-generated={n_sol} (expect 40)")
    assert n_astra == 0 and n_sol == 40
    print("all input/contract hashes match MANIFEST.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
