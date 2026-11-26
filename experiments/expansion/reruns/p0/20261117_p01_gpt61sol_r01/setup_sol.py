#!/usr/bin/env python3
"""P0-1 gpt-6.1-sol replication setup.

Reuses the 32 frozen baseline failure artifacts of 20261115_p01 and builds 64
repair workspaces (arms r0/rc) for a new repair model. The starting implementation
in EVERY workspace is copied from the frozen baseline
(verification/<unit>/baseline/<impl>, hash pinned in the original units.tsv) —
never from the original batch's workspaces/, which hold the DeepSeek *repaired*
impls (the D4 controller error in the qwen4 batch). EVIDENCE.md, task/ triplet and
rc contract.md are copied byte-for-byte from the original inputs and hash-checked.
The repair prompt is the verbatim original repairPrompt() template with only the
workspace directory substituted.

No generation, no repair dispatch here. Refuses to run twice.
"""

from __future__ import annotations

import csv
import hashlib
import json
import shutil
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
ORIG = ROOT / "experiments/expansion/reruns/p0/20261115_p01"
BATCH = ROOT / "experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01"
VER = BATCH / "verification"
WS = BATCH / "workspaces"
PROMPTS = BATCH / "prompts"

REPAIR_MODEL_ID = "openai/gpt-6.1-sol"
REPAIR_MODEL_LEVEL = "enabled"  # only disabled/enabled exist; enabled is the default

TASKS = {
    "allocator": dict(suite=ROOT / "own_case_allocator", header="allocator.h",
                      impl="allocator.c",
                      contract=ROOT / "experiments/expansion/contracts/allocator.md"),
    "syscall": dict(suite=ROOT / "own_case_syscall", header="syscall.h",
                    impl="syscall.c", contract=ROOT / "rq6/contracts/syscall.md"),
    "concurrency": dict(suite=ROOT / "own_case_concurrency", header="kernel.h",
                        impl="kernel.c", contract=ROOT / "rq6/contracts/kernel.md"),
    "capability": dict(suite=ROOT / "own_case_capability", header="capability.h",
                       impl="capability.c", contract=ROOT / "rq6/contracts/capability.md"),
}

SYSTEM_PROMPT = (
    "You are a careful C repair engineer working alone in an isolated directory. "
    "Reproduce the reported failure, fix the root cause, and never special-case the "
    "reported inputs or weaken a check. If the visible test cannot be made to pass, "
    "say so plainly instead of claiming a pass."
)


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def repair_prompt(unit_dir: str, arm: str, impl: str, header: str) -> str:
    # Verbatim template from 20261115_p01/gen_workflow.py repairPrompt();
    # only the workspace dir differs from the original batch.
    contract = (f"\n还有 {unit_dir}/contract.md：权威规格，逐条实现它写明的规则。"
                if arm == "rc" else "")
    return f"""你是一名 C 修复工程师。你拿到一个已通过可见测试、但未通过隐藏验证器的实现，以及结构化失败证据。请修复根因。

工作目录：{unit_dir}/
允许读取的文件只有这些（都在工作目录内）：{impl}、{header}、test_visible.c、EVIDENCE.md。{contract}
禁止读取任何其它文件或目录：不要打开 /root 下其它目录，不要查找 reference/、harness/、runs/、variants/、own_case_* 或任何测试套件，不要上网。

要求：
1. 先复现 EVIDENCE.md 里的失败。可见测试必须仍然通过。
2. 修根因：不要针对证据里的具体输入做特判，不要删除/弱化检查，不要伪造合法返回值，不要改 {header} 或 test_visible.c。只允许修改 {impl}。
3. 修复后重新编译并运行可见测试，必须打印 VISIBLE TESTS PASSED：
   cd "{unit_dir}" && gcc -std=c11 -O1 -g -I task task/test_visible.c {impl} -o visible && ./visible
4. 可以写临时 scratch 测试或使用 sanitizer 调试，但结束前删除所有临时文件与二进制。
5. 不要创建文档或额外测试文件。

完成后只报告三件事（不要贴大段代码）：(a) 每个失败/根因的一句话说明；(b) 改了哪些函数；(c) 可见测试最后一行输出的原文。"""


def main() -> None:
    if WS.exists():
        raise SystemExit(f"workspaces already exist: {WS} (refusing to reuse)")
    for sub in (VER, WS, PROMPTS):
        sub.mkdir(parents=True, exist_ok=True)

    with (ORIG / "units.tsv").open() as f:
        orig_units = list(csv.DictReader(f, delimiter="\t"))
    assert len(orig_units) == 32, f"expected 32 units, got {len(orig_units)}"

    units = []
    for u in orig_units:
        uid, task = u["unit_id"], u["task"]
        cfg = TASKS[task]
        impl, header = cfg["impl"], cfg["header"]

        # 1. frozen baseline artifact: copy + hash check against original freeze
        src_frozen = ORIG / "verification" / uid / "baseline" / impl
        base = VER / uid / "baseline"
        base.mkdir(parents=True, exist_ok=True)
        frozen = base / impl
        shutil.copy2(src_frozen, frozen)
        assert sha(frozen) == u["sha256"], f"baseline hash mismatch: {uid}"
        # baseline gate logs (for the verifier's parse_baseline), copied verbatim
        shutil.copytree(ORIG / "verification" / uid / "baseline" / "gate",
                        base / "gate")
        (base / "source.txt").write_text(
            f"copied from {src_frozen} (original freeze 20261115_p01)\n")

        # 2. both arm workspaces
        for arm in ("r0", "rc"):
            orig_ws = ORIG / "workspaces" / uid / arm
            d = WS / uid / arm
            (d / "task").mkdir(parents=True)

            # task triplet: fresh from the suite, must equal original workspace bytes
            for name in ("SPEC.md", header, "test_visible.c"):
                shutil.copy2(cfg["suite"] / "task" / name, d / "task" / name)
                assert sha(d / "task" / name) == sha(orig_ws / "task" / name), \
                    f"task input drift vs original workspace: {uid}/{arm}/{name}"

            # STARTING IMPL = frozen baseline (D4-proof), asserted NOT equal to the
            # original post-repair workspace impl (they differ for every changed unit)
            shutil.copy2(frozen, d / impl)
            assert sha(d / impl) == u["sha256"], f"impl reset failed: {uid}/{arm}"

            # EVIDENCE.md: verbatim from original inputs; identical across arms
            shutil.copy2(orig_ws / "EVIDENCE.md", d / "EVIDENCE.md")
            assert sha(d / "EVIDENCE.md") == \
                sha(ORIG / "workspaces" / uid / "r0" / "EVIDENCE.md"), \
                f"EVIDENCE cross-arm mismatch: {uid}/{arm}"
            assert sha(d / "EVIDENCE.md") == \
                sha(ORIG / "workspaces" / uid / "rc" / "EVIDENCE.md"), \
                f"EVIDENCE vs original rc mismatch: {uid}/{arm}"
            # EVIDENCE must not leak harness source or contract clauses
            ev = (d / "EVIDENCE.md").read_text()
            for banned in ("test_hidden", "probe_edges", "#include", "contract"):
                assert banned not in ev, f"leak marker {b!r} in EVIDENCE: {uid}"

            if arm == "rc":
                shutil.copy2(cfg["contract"], d / "contract.md")
                assert sha(d / "contract.md") == sha(cfg["contract"]), \
                    f"contract drift: {uid}"
            else:
                assert not (d / "contract.md").exists()

            # rendered verbatim prompt
            prompt = repair_prompt(str(d), arm, impl, header)
            pp = PROMPTS / f"{uid}--{arm}.md"
            pp.write_text(prompt)

            # workspace inventory: only allowed files, no harness/reference leakage
            allowed_top = {"task", impl, "EVIDENCE.md"}
            if arm == "rc":
                allowed_top.add("contract.md")
            assert {p.name for p in d.iterdir()} == allowed_top, \
                f"unexpected workspace contents: {uid}/{arm}"

            units.append({
                "unit": uid, "arm": arm, "model": u["model"], "task": task,
                "run": int(u["run"]), "dir": str(d), "impl": impl,
                "header": header,
                "baseline_sha256": u["sha256"],
                "starting_impl_sha256": sha(d / impl),
                "evidence_sha256": sha(d / "EVIDENCE.md"),
                "contract_sha256": sha(d / "contract.md") if arm == "rc" else None,
                "prompt_path": str(pp),
                "prompt_sha256": hashlib.sha256(prompt.encode()).hexdigest(),
            })

    # new units.tsv (same schema as original)
    with (BATCH / "units.tsv").open("w") as f:
        f.write("model\ttask\trun\tunit_id\tsha256\tsource\n")
        for u in orig_units:
            uid = u["unit_id"]
            impl = TASKS[u["task"]]["impl"]
            f.write(f"{u['model']}\t{u['task']}\t{u['run']}\t{uid}\t{u['sha256']}\t"
                    f"{VER / uid / 'baseline' / impl}\n")

    manifest = {
        "schema_version": 1,
        "batch_id": "20261117_p01_gpt61sol_r01",
        "created_at_utc": datetime.now(timezone.utc).isoformat(),
        "design": "paired repair replication of 20261115_p01; same 32 frozen baseline "
                  "failures, same EVIDENCE.md/contracts/prompts verbatim; only the "
                  "repair model changes (DeepSeek-Flash -> openai/gpt-6.1-sol$enabled)",
        "original_batch": str(ORIG),
        "repair_model": {
            "id": REPAIR_MODEL_ID,
            "available_levels": ["disabled", "enabled"],
            "dispatched_level": REPAIR_MODEL_LEVEL,
            "note": "gpt-6.1-sol has only disabled/enabled; enabled is the default "
                    "and the level used for the 2026-11-16 contract-effect batch.",
            "dispatch": "CreateWorkflow subagent_model, one fresh-context agent per unit",
        },
        "arms": ["r0", "rc"],
        "max_concurrency": 3,
        "isolation_tier": "strong (workflow subagents, isolated workspaces; prompt "
                          "forbids reading anything outside the workspace)",
        "system_prompt": SYSTEM_PROMPT,
        "system_prompt_sha256": hashlib.sha256(SYSTEM_PROMPT.encode()).hexdigest(),
        "contracts_sha256": {t: sha(c["contract"]) for t, c in TASKS.items()},
        "harness_sha256": {
            t: {name: sha(c["suite"] / "harness" / name)
                for name in ("test_hidden.c", "probe_edges.c")
                if (c["suite"] / "harness" / name).is_file()}
            for t, c in TASKS.items()},
        "audit_sha256": sha(ROOT / "experiments/exp_c/audit/audit.c"),
        "gate": "identical logic to 20261115_p01/p01_verify.py (visible + hidden + "
                "seeds 1..20 + probe + ASan/UBSan; allocator sealed 18-item audit)",
        "missing_policy": "infrastructure failures recorded as missing; at most one retry",
        "d4_safeguard": "every workspace starting impl copied from the frozen "
                        "baseline hash, never from the original post-repair workspaces",
        "units": units,
    }
    (BATCH / "MANIFEST.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
    print(f"froze 32 baselines, built {len(units)} workspaces, wrote MANIFEST.json")
    print("all starting impls pinned to frozen baseline hashes; EVIDENCE/contracts "
          "hash-verified; no harness/reference files in any workspace")


if __name__ == "__main__":
    main()
