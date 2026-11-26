#!/usr/bin/env python3
"""Create the MiniMax-M3.1-Flash contract-effect batch inputs (before any generation).

Writes MANIFEST.json, builds the 40 isolated generation directories
(4 tasks x 5 replicates x 2 arms), renders each unit's PROMPT.md verbatim from
rq6/prompts/{baseline,core}.md, and records every input hash.

The prompt templates are used verbatim; only {DIR}, {HDR} and {IMPL} are
substituted.  No other text is added to the dispatched prompt.
"""

from __future__ import annotations

import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
GEN_ROOT = Path("/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash")
SLUG = "minimax-m3.1-flash"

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
ARM_PROMPT = {"baseline": "baseline", "contract": "core"}
ARMS = ["baseline", "contract"]
REPS = 5


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    if GEN_ROOT.exists():
        shutil.rmtree(GEN_ROOT)
    GEN_ROOT.mkdir(parents=True)
    for sub in ("units", "verification", "repair", "logs"):
        (BATCH / sub).mkdir(exist_ok=True)

    units = []
    for t in TASKS:
        suite = PROJECT / t["suite"]
        contract = PROJECT / t["contract"]
        for arm in ARMS:
            tpl = (PROJECT / PROMPTS[ARM_PROMPT[arm]]).read_text()
            for rep in range(1, REPS + 1):
                d = GEN_ROOT / t["key"] / arm / f"run{rep}"
                (d / "task").mkdir(parents=True)
                for name in ("SPEC.md", t["header"], "test_visible.c"):
                    shutil.copy2(suite / "task" / name, d / "task" / name)
                if arm == "contract":
                    shutil.copy2(contract, d / "contract.md")
                prompt = (tpl.replace("{DIR}", str(d))
                             .replace("{HDR}", t["header"])
                             .replace("{IMPL}", t["impl"]))
                (d / "PROMPT.md").write_text(prompt)
                units.append({
                    "unit": f"{t['key']}/{arm}/replicate-{rep:02d}",
                    "task": t["key"], "task_slug": t["slug"], "arm": arm,
                    "replicate": rep, "dir": str(d), "impl": t["impl"],
                    "header": t["header"],
                    "prompt_path": str(d / "PROMPT.md"),
                    "prompt_sha256": hashlib.sha256(prompt.encode()).hexdigest(),
                    "contract_sha256": sha(contract) if arm == "contract" else "",
                })

    (BATCH / "units_matrix.json").write_text(
        json.dumps([{"task": u["task"], "arm": u["arm"], "run": u["replicate"],
                     "dir": u["dir"], "hdr": u["header"], "impl": u["impl"]}
                    for u in units], indent=2, ensure_ascii=False) + "\n")

    manifest = {
        "schema_version": 2,
        "batch_id": "20261116_contract_effect_mm_r01",
        "created_at_utc": datetime.now(timezone.utc).isoformat(),
        "models": [{
            "id": "MiniMax-M3.1-Flash",
            "app_model_key": "mmodel",
            "reasoning": "none",
            "dispatch": "agentic-session (builtin create_chat_session, one fresh context per unit)",
            "resolved_id": "MiniMax-M3.1-Flash (session model inherited; explicit model=mmodel rejected by host for this remote target: CHAT_SESSION_MODEL_SELECTION_REJECTED)",
            "model_identity_evidence": "sub-session self-reported model 'MiniMax-M3.1-Flash'; host-side explicit selection unsupported, so the session model is the identity",
        }],
        "task_ids": [t["key"] for t in TASKS],
        "reps": REPS,
        "arms": ["baseline", "contract", "contract+repair"],
        "generation_arms": ARMS,
        "a3_baseline_repair": "not run (optional arm; not requested)",
        "isolation_tier": "weak (prompt-only; sessions run as root on the same host with full filesystem read access; leakage checked post hoc)",
        "workers": 3,
        "gate_definition": {
            "visible": "exit 0 and VISIBLE TESTS PASSED",
            "hidden": "default seed and seeds 1..20 all ALL HIDDEN TESTS PASSED",
            "probe": "0 FAIL/SKIP lines (T1: no probe, n/a)",
            "sanitizer": "no AddressSanitizer / runtime error / UBSan diagnostics",
            "final": "visible + hidden + seeds 20/20 + probe 0/n/a + ASan clean",
        },
        "timeout_policy": {"visible": 120, "hidden": 120, "seed": 60, "probe": 120, "asan": 120},
        "compiler_version": "gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0",
        "prompts_sha256": {k: sha(PROJECT / v) for k, v in PROMPTS.items()},
        "contracts_sha256": {t["key"]: sha(PROJECT / t["contract"]) for t in TASKS},
        "task_inputs_sha256": {
            t["key"]: {name: sha(PROJECT / t["suite"] / "task" / name)
                       for name in ("SPEC.md", t["header"], "test_visible.c")}
            for t in TASKS},
        "harness_sha256": {
            t["key"]: {name: sha(PROJECT / t["suite"] / "harness" / name)
                       for name in ("test_hidden.c", "probe_edges.c", "run_hidden.sh",
                                    "run_asan.sh", "requirements.md")
                       if (PROJECT / t["suite"] / "harness" / name).is_file()}
            for t in TASKS},
        "single_model_caveat": "single-model replication; do not generalise to a model family",
        "missing_policy": "infrastructure failures recorded as missing; at most one retry in attempt-02; excluded from model-failure counts",
        "generation_root": str(GEN_ROOT),
        "units": units,
    }
    (BATCH / "MANIFEST.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
    print(f"created {len(units)} generation dirs under {GEN_ROOT}")
    print(f"wrote {BATCH/'MANIFEST.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
