#!/usr/bin/env python3
"""Create the contract-effect batch inputs (before any generation).

Writes MANIFEST.json, builds the 40 isolated generation directories
(4 tasks x 5 replicates x 2 arms), and records every input hash.
"""

from __future__ import annotations

import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_r01"
GEN_ROOT = Path("/tmp/20261115_contract_effect_r01_doubao-seed-evolving")

TASKS = [
    dict(key="T1", slug="allocator", suite="own_case_allocator",
         header="allocator.h", impl="allocator.c",
         contract="experiments/expansion/contracts/allocator.md"),
    dict(key="T3", slug="syscall", suite="own_case_syscall",
         header="syscall.h", impl="syscall.c",
         contract="rq6/contracts/syscall.md"),
    dict(key="T4", slug="concurrency", suite="own_case_concurrency",
         header="kernel.h", impl="kernel.c",
         contract="rq6/contracts/kernel.md"),
    dict(key="T6", slug="capability", suite="own_case_capability",
         header="capability.h", impl="capability.c",
         contract="rq6/contracts/capability.md"),
]

PROMPTS = {
    "baseline": "rq6/prompts/baseline.md",
    "core": "rq6/prompts/core.md",
    "repair": "rq6/prompts/repair.md",
}
ARMS = ["baseline", "contract"]
REPS = 5


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    if GEN_ROOT.exists():
        shutil.rmtree(GEN_ROOT)
    GEN_ROOT.mkdir(parents=True)
    (BATCH / "units").mkdir(exist_ok=True)
    (BATCH / "verification").mkdir(exist_ok=True)
    (BATCH / "repair").mkdir(exist_ok=True)
    (BATCH / "logs").mkdir(exist_ok=True)

    units = []
    for t in TASKS:
        suite = PROJECT / t["suite"]
        contract = PROJECT / t["contract"]
        for arm in ARMS:
            for rep in range(1, REPS + 1):
                d = GEN_ROOT / t["slug"] / arm / f"run{rep}"
                (d / "task").mkdir(parents=True)
                for name in ("SPEC.md", t["header"], "test_visible.c"):
                    shutil.copy2(suite / "task" / name, d / "task" / name)
                if arm == "contract":
                    shutil.copy2(contract, d / "contract.md")
                units.append({
                    "unit": f"{t['key']}/{arm}/replicate-{rep:02d}",
                    "task": t["key"],
                    "task_slug": t["slug"],
                    "arm": arm,
                    "replicate": rep,
                    "dir": str(d),
                    "impl": t["impl"],
                    "header": t["header"],
                    "contract_sha256": sha(contract) if arm == "contract" else "",
                })

    manifest = {
        "batch_id": "20261115_contract_effect_r01",
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "model": "new-provider-2/doubao-seed-evolving",
        "reasoning_variant": "enabled",
        "tasks": [t["key"] for t in TASKS],
        "arms": ["baseline", "contract", "contract+repair"],
        "generation_arms": ARMS,
        "replicates_per_cell": REPS,
        "single_model_caveat": "single-model replication; do not generalise to the model family",
        "prompts": {k: {"path": v, "sha256": sha(PROJECT / v)} for k, v in PROMPTS.items()},
        "contracts": {
            t["key"]: {"path": t["contract"], "sha256": sha(PROJECT / t["contract"])}
            for t in TASKS
        },
        "task_inputs": {
            t["key"]: {
                "suite": t["suite"],
                "header": t["header"],
                "impl": t["impl"],
                "sha256": {
                    name: sha(PROJECT / t["suite"] / "task" / name)
                    for name in ("SPEC.md", t["header"], "test_visible.c")
                },
            }
            for t in TASKS
        },
        "harness": {
            t["key"]: {
                "suite": t["suite"],
                "sha256": {
                    name: sha(PROJECT / t["suite"] / "harness" / name)
                    for name in ("test_hidden.c", "probe_edges.c", "run_hidden.sh",
                                 "run_asan.sh", "requirements.md")
                    if (PROJECT / t["suite"] / "harness" / name).is_file()
                },
            }
            for t in TASKS
        },
        "gate": {
            "visible": "exit 0 and VISIBLE TESTS PASSED",
            "hidden": "default seed and seeds 1..20 all ALL HIDDEN TESTS PASSED",
            "probe": "0 FAIL/SKIP lines (T1: no probe, n/a)",
            "sanitizer": "no AddressSanitizer / runtime error / UBSan diagnostics",
            "final": "visible + hidden + seeds 20/20 + probe 0/n/a + ASan clean",
        },
        "repair_policy": {
            "queue": "A1 full-gate failures only",
            "rounds": 1,
            "model": "same as generation",
            "evidence": "hidden/probe failure names + observed/expected + reproducer; no hidden source",
            "prompt": "rq6/prompts/repair.md",
        },
        "missing_policy": "infrastructure failures recorded as missing; at most one retry in attempt-02; excluded from model-failure counts",
        "workflow_runs": {"generation": "", "repair": ""},
        "generation_root": str(GEN_ROOT),
        "units": units,
    }
    (BATCH / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False))
    print(f"created {len(units)} generation dirs under {GEN_ROOT}")
    print(f"wrote {BATCH/'MANIFEST.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
