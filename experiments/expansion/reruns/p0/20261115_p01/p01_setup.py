#!/usr/bin/env python3
"""P0-1 setup: freeze 32 baseline artifacts, run baseline gates, generate
neutral EVIDENCE.md per unit, and build the 64 repair workspaces (arms r0/rc)."""

from __future__ import annotations

import hashlib
import shutil
import subprocess
from pathlib import Path

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = ROOT / "experiments/expansion/reruns/p0/20261115_p01"
VER = BATCH / "verification"
WS = BATCH / "workspaces"

TASKS = {
    "allocator": dict(suite=ROOT / "own_case_allocator", header="allocator.h",
                      impl="allocator.c",
                      contract=ROOT / "experiments/expansion/contracts/allocator.md",
                      probe=False, audit=True),
    "syscall": dict(suite=ROOT / "own_case_syscall", header="syscall.h",
                    impl="syscall.c", contract=ROOT / "rq6/contracts/syscall.md",
                    probe=True, audit=False),
    "concurrency": dict(suite=ROOT / "own_case_concurrency", header="kernel.h",
                        impl="kernel.c", contract=ROOT / "rq6/contracts/kernel.md",
                        probe=True, audit=False),
    "capability": dict(suite=ROOT / "own_case_capability", header="capability.h",
                       impl="capability.c", contract=ROOT / "rq6/contracts/capability.md",
                       probe=True, audit=False),
}

AUDIT = ROOT / "experiments/exp_c/audit/audit.c"
SEEDS = list(range(1, 21))
TIMEOUT = 180

# (model, task, runs, source dir, per-run name) — source paths from the 2026-11-15 recon.
UNITS = [
    ("v4pro", "syscall", [1, 2, 3, 4, 5], Path("/tmp/exp_full/v4pro/syscall/baseline"), "syscall.c"),
    ("v4pro", "capability", [1, 2, 3], Path("/tmp/exp_full/v4pro/capability/baseline"), "capability.c"),
    ("v4pro", "allocator", [1, 2, 3, 4, 5], Path("/tmp/exp_full/v4pro_stage2/allocator/baseline"), "allocator.c"),
    ("v4pro", "concurrency", [1, 2, 3, 4, 5], Path("/tmp/exp_full/v4pro_stage2/concurrency/baseline"), "kernel.c"),
    ("flash", "allocator", [1, 2, 3, 4, 5], Path("/tmp/exp_full/flash_stage3/allocator/baseline"), "allocator.c"),
    ("flash", "syscall", [1, 2, 3, 4, 5], ROOT / "rq6/runs/baseline/syscall", "syscall.c"),
    ("flash", "concurrency", [1, 3, 4, 5], ROOT / "rq6/runs/baseline/kernel", "kernel.c"),
]


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd: list[str], timeout: int = TIMEOUT) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                           errors="replace",
                           env={"PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0",
                                "UBSAN_OPTIONS": "halt_on_error=1"})
        return p.returncode, p.stdout + "\n" + p.stderr
    except subprocess.TimeoutExpired as e:
        out = e.stdout if isinstance(e.stdout, str) else (e.stdout or b"").decode("utf-8", "replace")
        err = e.stderr if isinstance(e.stderr, str) else (e.stderr or b"").decode("utf-8", "replace")
        return 124, out + "\n" + err + "\nTIMEOUT\n"


def fail_names(out: str, prefix: str) -> list[str]:
    names = []
    for line in out.splitlines():
        if line.startswith(prefix):
            names.append(line[len(prefix):].split(":")[0].strip())
    return names


def gate(cfg: dict, src: Path, logdir: Path) -> dict:
    logdir.mkdir(parents=True, exist_ok=True)
    taskdir = cfg["suite"] / "task"
    header, impl = cfg["header"], cfg["impl"]
    # visible
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                   str(taskdir / "test_visible.c"), str(src), "-o", "/tmp/p01_vis"])
    (logdir / "visible-build.log").write_text(out)
    if rc == 0:
        rc, out = run(["/tmp/p01_vis"])
    (logdir / "visible-run.log").write_text(out)
    row = {"visible_ok": rc == 0 and "VISIBLE TESTS PASSED" in out, "visible_rc": rc}

    # hidden default + seeds
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                   str(cfg["suite"] / "harness/test_hidden.c"), str(src), "-o", "/tmp/p01_hid"])
    (logdir / "hidden-build.log").write_text(out)
    hidden_fails = []
    clean = crash = hang = fail = 0
    if rc == 0:
        rc, out = run(["/tmp/p01_hid"])
        (logdir / "hidden-default.log").write_text(out)
        hidden_fails += fail_names(out, "[FAIL] ")
        row["hidden_ok"] = rc == 0
        row["hidden_rc"] = rc
        for s in SEEDS:
            rc, out = run(["/tmp/p01_hid", str(s)], timeout=60)
            if rc == 0:
                clean += 1
            elif rc == 124:
                hang += 1
            elif rc == 139 or rc < 0:
                crash += 1
            else:
                fail += 1
        (logdir / f"hidden-seeds.log").write_text(
            f"clean={clean} crash={crash} hang={hang} fail={fail}\n")
    else:
        row["hidden_ok"], row["hidden_rc"] = False, rc
    row.update(seeds_clean=clean, seeds_crash=crash, seeds_hang=hang, seeds_fail=fail)

    # probe
    if cfg["probe"]:
        rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                       str(cfg["suite"] / "harness/probe_edges.c"), str(src), "-o", "/tmp/p01_prb"])
        (logdir / "probe-build.log").write_text(out)
        if rc == 0:
            rc, out = run(["/tmp/p01_prb"])
            (logdir / "probe.log").write_text(out)
            row["probe_fails"] = fail_names(out, "FAIL ")
        else:
            row["probe_fails"] = ["BUILD_FAIL"]
    else:
        row["probe_fails"] = []

    # ASan/UBSan hidden default
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{taskdir}",
                   str(cfg["suite"] / "harness/test_hidden.c"), str(src), "-o", "/tmp/p01_asan"])
    (logdir / "asan-build.log").write_text(out)
    if rc == 0:
        rc, out = run(["/tmp/p01_asan"])
        (logdir / "asan-run.log").write_text(out)
        dirty = ("AddressSanitizer" in out or "runtime error:" in out
                 or "UndefinedBehaviorSanitizer" in out)
        row["asan_dirty"] = dirty
        row["asan_rc"] = rc
    else:
        row["asan_dirty"], row["asan_rc"] = None, rc

    # allocator sealed audit
    if cfg["audit"]:
        rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                       str(AUDIT), str(src), "-o", "/tmp/p01_aud"])
        if rc == 0:
            rc, out = run(["/tmp/p01_aud"])
            (logdir / "audit.log").write_text(out)
            row["audit_fails"] = fail_names(out, "[FAIL] ")
            row["audit_rc"] = rc
        else:
            row["audit_fails"], row["audit_rc"] = ["BUILD_FAIL"], rc
    else:
        row["audit_fails"] = []

    row["hidden_fails"] = hidden_fails
    return row


def evidence_md(model: str, task: str, run_id: int, row: dict, unit_id: str, sha: str) -> str:
    lines = [
        f"# EVIDENCE — {unit_id}（baseline 产物，修复前主控复跑）",
        "",
        f"- 实现文件：{TASKS[task]['impl']}（SHA-256 前 16 位 {sha[:16]}…）",
        f"- 可见测试：{'通过' if row['visible_ok'] else '未通过'}。",
        "",
        "以下是主控对冻结产物独立复跑 hidden/probe/ASan 观察到的失败。"
        "修根因，不要针对下面的具体输入做特判。",
        "",
    ]
    if row["hidden_fails"]:
        lines.append("## hidden 默认套件失败项")
        lines.append("")
        for n in row["hidden_fails"]:
            lines.append(f"- `{n}`")
        lines.append("")
    lines.append(f"## rng seed 扫描（1..{len(SEEDS)}）")
    lines.append("")
    lines.append(f"- clean={row['seeds_clean']} crash={row['seeds_crash']} "
                 f"hang={row['seeds_hang']} fail={row['seeds_fail']}")
    lines.append("")
    if row["probe_fails"]:
        lines.append("## 逐项探针失败项")
        lines.append("")
        for n in row["probe_fails"]:
            lines.append(f"- `{n}`")
        lines.append("")
    if row["audit_fails"]:
        lines.append("## 封存审计（18 项）失败项")
        lines.append("")
        for n in row["audit_fails"]:
            lines.append(f"- `{n}`")
        lines.append("")
    if row.get("audit_rc") == 124:
        lines.append("## 注意：封存审计运行超时（hang，退出码 124）")
        lines.append("")
    if row["asan_dirty"]:
        lines.append("## 注意：ASan/UBSan 有诊断输出（见主控日志）")
        lines.append("")
    return "\n".join(lines)


def main() -> None:
    rows = []
    for model, task, runs, srcdir, implname in UNITS:
        cfg = TASKS[task]
        for r in runs:
            src = srcdir / f"run{r}" / implname
            if not src.is_file():
                print(f"MISSING {src}")
                continue
            unit_id = f"{model}--{task}--r{r}"
            # freeze baseline
            base = VER / unit_id / "baseline"
            base.mkdir(parents=True, exist_ok=True)
            frozen = base / cfg["impl"]
            shutil.copy2(src, frozen)
            sha = sha256(frozen)
            # baseline gate
            row = gate(cfg, frozen, base / "gate")
            rows.append((model, task, r, unit_id, sha, row))
            (base / "source.txt").write_text(str(src))
            print(f"{unit_id}: hidden_ok={row['hidden_ok']} seeds_clean={row['seeds_clean']} "
                  f"probe={len(row['probe_fails'])} audit={len(row['audit_fails'])} "
                  f"asan_dirty={row['asan_dirty']}")

            # build workspaces for both arms
            for arm in ("r0", "rc"):
                d = WS / unit_id / arm
                taskdir = d / "task"
                taskdir.mkdir(parents=True, exist_ok=True)
                for name in ("SPEC.md", cfg["header"], "test_visible.c"):
                    shutil.copy2(cfg["suite"] / "task" / name, taskdir / name)
                shutil.copy2(frozen, d / cfg["impl"])
                if arm == "rc":
                    shutil.copy2(cfg["contract"], d / "contract.md")
                ev = evidence_md(model, task, r, row, unit_id, sha)
                (d / "EVIDENCE.md").write_text(ev)

    # units.tsv freeze
    with (BATCH / "units.tsv").open("w") as f:
        f.write("model\ttask\trun\tunit_id\tsha256\tsource\n")
        for model, task, r, unit_id, sha, row in rows:
            f.write(f"{model}\t{task}\t{r}\t{unit_id}\t{sha}\t{VER / unit_id / 'baseline' / TASKS[task]['impl']}\n")
    print(f"froze {len(rows)} units")


if __name__ == "__main__":
    main()
