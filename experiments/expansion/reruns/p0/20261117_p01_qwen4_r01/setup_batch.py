#!/usr/bin/env python3
"""P0-1 Qwen4-Max replication setup: reuse the 32 frozen baseline artifacts and
the 64 original repair workspaces byte-for-byte, render the verbatim original
repair prompt with only the workspace dir substituted, write MANIFEST.json.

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
BATCH = ROOT / "experiments/expansion/reruns/p0/20261117_p01_qwen4_r01"
VER = BATCH / "verification"
WS = BATCH / "workspaces"
PROMPTS = BATCH / "prompts"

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
    for sub in (VER, WS, PROMPTS, BATCH / "logs/model_identity"):
        sub.mkdir(parents=True, exist_ok=True)

    with (ORIG / "units.tsv").open() as f:
        orig_units = list(csv.DictReader(f, delimiter="\t"))
    assert len(orig_units) == 32, f"expected 32 units, got {len(orig_units)}"

    units = []
    for u in orig_units:
        uid, task = u["unit_id"], u["task"]
        cfg = TASKS[task]
        impl = cfg["impl"]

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

        # 2. both arm workspaces: byte-for-byte copy of the original workspaces
        for arm in ("r0", "rc"):
            orig_ws = ORIG / "workspaces" / uid / arm
            d = WS / uid / arm
            shutil.copytree(orig_ws, d)
            file_hashes = {}
            for p in sorted(d.rglob("*")):
                if p.is_file():
                    rel = p.relative_to(d)
                    orig_p = orig_ws / rel
                    assert sha(p) == sha(orig_p), f"workspace copy mismatch: {uid}/{arm}/{rel}"
                    file_hashes[str(rel)] = sha(p)
            # EVIDENCE.md identical across arms (original guarantee, re-checked)
            assert sha(d / "EVIDENCE.md") == sha(WS / uid / "r0" / "EVIDENCE.md")
            if arm == "rc":
                assert sha(d / "contract.md") == sha(cfg["contract"]), \
                    f"contract drift: {uid}"

            prompt = repair_prompt(str(d), arm, impl, cfg["header"])
            pp = PROMPTS / f"{uid}--{arm}.md"
            pp.write_text(prompt)
            units.append({
                "unit": uid, "arm": arm, "model": u["model"], "task": task,
                "run": int(u["run"]), "dir": str(d), "impl": impl,
                "header": cfg["header"],
                "baseline_sha256": u["sha256"],
                "workspace_sha256": file_hashes,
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
        "batch_id": "20261117_p01_qwen4_r01",
        "created_at_utc": datetime.now(timezone.utc).isoformat(),
        "design": "paired repair replication of 20261115_p01; same 32 frozen baseline "
                  "failures, same EVIDENCE.md/contracts/prompts verbatim; only the "
                  "repair model changes (DeepSeek-Flash -> Qwen4-Max)",
        "original_batch": str(ORIG),
        "repair_model": {
            "id": "Qwen4-Max",
            "app_model_key": "qmodel_latest",
            "reasoning": "high (catalog defaultEffort; session reasoningEffort=null)",
            "dispatch": "agentic-session (builtin create_chat_session, one fresh context per unit)",
            "model_selection": "session inheritance (explicit model=qmodel_latest rejected by host in 20261116 qwen4 batch)",
            "controller_session": "bed48c07-b46d-48c7-807f-44895224bc81",
            "controller_runtime_config": {"model": "qmodel_latest", "reasoningEffort": None},
        },
        "arms": ["r0", "rc"],
        "workers": 3,
        "isolation_tier": "weak (prompt-only; sessions run as root on the same host; leakage checked post hoc)",
        "system_prompt": SYSTEM_PROMPT,
        "system_prompt_sha256": hashlib.sha256(SYSTEM_PROMPT.encode()).hexdigest(),
        "contracts_sha256": {t: sha(c["contract"]) for t, c in TASKS.items()},
        "harness_sha256": {
            t: {name: sha(c["suite"] / "harness" / name)
                for name in ("test_hidden.c", "probe_edges.c")
                if (c["suite"] / "harness" / name).is_file()}
            for t, c in TASKS.items()},
        "audit_sha256": sha(ROOT / "experiments/exp_c/audit/audit.c"),
        "gate": "identical logic to 20261115_p01/p01_verify.py (visible + hidden + seeds 1..20 "
                "+ probe + ASan/UBSan; allocator sealed 18-item audit)",
        "missing_policy": "infrastructure failures recorded as missing; at most one retry in attempt-02",
        "units": units,
    }
    (BATCH / "MANIFEST.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
    print(f"froze 32 baselines, built {len(units)} workspaces, wrote MANIFEST.json")


if __name__ == "__main__":
    main()