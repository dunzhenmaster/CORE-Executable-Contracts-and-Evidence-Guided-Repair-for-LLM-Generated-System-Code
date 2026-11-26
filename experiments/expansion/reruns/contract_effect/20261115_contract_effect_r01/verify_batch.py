#!/usr/bin/env python3
"""Freeze and verify the 40 doubao contract-effect generation units.

Gate (same as verify_v4pro_a/b): visible, hidden default + seeds 1..20,
per-check probe (T1: n/a), ASan/UBSan. The controller runs everything; the
generation agents' self-reports are not evidence.
"""

from __future__ import annotations

import csv
import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_r01"
MANIFEST = BATCH / "MANIFEST.json"
UNITS = BATCH / "units"
VERIF = BATCH / "verification"
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")

SUITES = {
    "T1": ("own_case_allocator", "allocator.h", "allocator.c", False),
    "T3": ("own_case_syscall", "syscall.h", "syscall.c", True),
    "T4": ("own_case_concurrency", "kernel.h", "kernel.c", True),
    "T6": ("own_case_capability", "capability.h", "capability.c", True),
}
CONTRACTS = {
    "T1": PROJECT / "experiments/expansion/contracts/allocator.md",
    "T3": PROJECT / "rq6/contracts/syscall.md",
    "T4": PROJECT / "rq6/contracts/kernel.md",
    "T6": PROJECT / "rq6/contracts/capability.md",
}


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd: list[str], cwd: Path | None = None, timeout: int = 60) -> tuple[int, str, str]:
    try:
        p = subprocess.run(cmd, cwd=str(cwd) if cwd else None, capture_output=True,
                           text=True, timeout=timeout, env=ENV, errors="replace")
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout or ""
        err = exc.stderr or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        return 124, out, err + f"\nTIMEOUT after {timeout}s\n"


def write_log(stem: Path, out: str, err: str) -> None:
    stem.parent.mkdir(parents=True, exist_ok=True)
    stem.with_suffix(".stdout.txt").write_text(out)
    stem.with_suffix(".stderr.txt").write_text(err)


def fails(text: str, prefix: str = "[FAIL] ") -> list[str]:
    return [ln[len(prefix):].strip() for ln in text.splitlines() if ln.startswith(prefix)]


def probe_fails(text: str) -> list[str]:
    return ([ln[5:].strip() for ln in text.splitlines() if ln.startswith("FAIL ")]
            + [ln[5:].strip() for ln in text.splitlines() if ln.startswith("SKIP ")])


def verify_unit(unit: dict[str, object]) -> dict[str, object]:
    task = str(unit["task"])
    arm = str(unit["arm"])
    rep = int(unit["replicate"])
    suite_name, header, impl, has_probe = SUITES[task]
    suite = PROJECT / suite_name
    src = Path(str(unit["dir"])) / impl
    tag = f"{task}_{arm}_{rep}"
    dest = UNITS / "doubao" / task / arm / f"replicate-{rep:02d}" / "attempt-01"
    logs = VERIF / "doubao" / task / arm / f"replicate-{rep:02d}"

    row: dict[str, object] = {
        "model": "doubao-seed-evolving", "reasoning": "enabled",
        "task": task, "arm": arm, "replicate": rep, "attempt": "attempt-01",
        "source_dir": str(unit["dir"]), "artifact_path": "", "sha256": "",
        "bytes": "", "visible": "", "hidden": "", "hidden_fails": "",
        "seeds_clean": "", "seed_fails": "", "probe_fail": "", "probe_names": "", "asan": "",
        "task_files": "", "contract_ok": "", "final": "", "status": "", "note": "",
    }
    if not src.is_file():
        row.update(status="missing", final="MISSING",
                   note="no implementation produced")
        return row

    # Isolation check: task files and contract must be the verbatim inputs.
    changed = []
    for name in ("SPEC.md", header, "test_visible.c"):
        if sha(Path(str(unit["dir"])) / "task" / name) != sha(suite / "task" / name):
            changed.append(name)
    row["task_files"] = "ok" if not changed else "MODIFIED:" + ",".join(changed)
    if arm == "baseline":
        row["contract_ok"] = "n/a"
    else:
        cpath = Path(str(unit["dir"])) / "contract.md"
        row["contract_ok"] = ("ok" if cpath.is_file()
                              and sha(cpath) == sha(CONTRACTS[task]) else "MODIFIED")

    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest / impl)
    row.update(artifact_path=str(dest / impl), sha256=sha(dest / impl),
               bytes=(dest / impl).stat().st_size, status="frozen")

    # Freeze the task inputs actually used by this unit (for reproducibility).
    for name in ("SPEC.md", header, "test_visible.c"):
        shutil.copy2(Path(str(unit["dir"])) / "task" / name, dest / name)
    if arm == "contract":
        shutil.copy2(Path(str(unit["dir"])) / "contract.md", dest / "contract.md")

    # visible
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                        "task/test_visible.c", impl, "-o", f"/tmp/ce_v_{tag}"],
                       Path(str(unit["dir"])))
    if rc == 0:
        rc, out, err = run([f"/tmp/ce_v_{tag}"], timeout=60)
    row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"
    write_log(logs / "visible", out, err)

    # hidden: compile once, run default + seeds 1..20
    hb = f"/tmp/ce_h_{tag}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
                        f"-I{suite/'task'}", str(suite / "harness/test_hidden.c"),
                        str(src), "-o", hb])
    if rc != 0:
        row.update(hidden="BUILD_FAIL", hidden_fails="", seeds_clean=0,
                   seed_fails="", note="hidden build failed")
        write_log(logs / "hidden-build", out, err)
    else:
        rc, out, err = run([hb], timeout=60)
        row["hidden"] = "PASS" if rc == 0 and "ALL HIDDEN TESTS PASSED" in out else "FAIL"
        row["hidden_fails"] = "; ".join(fails(out))
        write_log(logs / "hidden", out, err)
        clean, bad = 0, []
        for s in range(1, 21):
            rc, out, err = run([hb, str(s)], timeout=20)
            if rc == 0 and "ALL HIDDEN TESTS PASSED" in out:
                clean += 1
            else:
                bad.append(str(s) + ("(hang)" if rc == 124 else ""))
        row["seeds_clean"] = clean
        row["seed_fails"] = ",".join(bad)
        write_log(logs / "seeds", f"clean={clean}/20 failing={row['seed_fails']}\n", "")

    # probe
    if not has_probe:
        row["probe_fail"] = "n/a"
        row["probe_names"] = "n/a"
    else:
        pb = f"/tmp/ce_p_{tag}"
        rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
                            f"-I{suite/'task'}", str(suite / "harness/probe_edges.c"),
                            str(src), "-o", pb])
        if rc != 0:
            row["probe_fail"] = "BUILD_FAIL"
            row["probe_names"] = "n/a"
        else:
            rc, out, err = run([pb], timeout=60)
            pf = probe_fails(out)
            row["probe_fail"] = str(len(pf)) if (rc == 0 or pf) else "CRASH"
            row["probe_names"] = "; ".join(pf)
        write_log(logs / "probe", out, err)

    # ASan/UBSan
    ab = f"/tmp/ce_a_{tag}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", f"-I{suite/'task'}",
                        str(suite / "harness/test_hidden.c"), str(src), "-o", ab])
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc, out2, err2 = run([ab], timeout=120)
        combined = out2 + err2
        dirty = ("AddressSanitizer" in combined or "runtime error:" in combined
                 or "UndefinedBehaviorSanitizer" in combined)
        ran = ("[PASS]" in out2 or "ALL HIDDEN TESTS PASSED" in out2
               or "HIDDEN TEST(S) FAILED" in out2)
        row["asan"] = ("sanitizer" if dirty else "timeout" if rc == 124
                       else "clean" if (rc == 0 and ran) else "hidden_fail")
        out, err = out2, err2
    write_log(logs / "asan", out, err)

    final = (row["task_files"] == "ok" and row["contract_ok"] in ("ok", "n/a")
             and row["visible"] == "PASS" and row["hidden"] == "PASS"
             and row["seeds_clean"] == 20
             and row["probe_fail"] in ("0", "n/a")
             and row["asan"] == "clean")
    row["final"] = "PASS" if final else "FAIL"
    return row


def main() -> int:
    manifest = json.loads(MANIFEST.read_text())
    rows = [verify_unit(u) for u in manifest["units"]]
    fields = list(rows[0].keys())
    with (BATCH / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(rows)

    a1_fail = [r for r in rows if r["task"] and r["arm"] == "contract"
               and r["status"] != "missing" and r["final"] != "PASS"]
    with (BATCH / "a1_failures.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["task", "replicate", "artifact_path",
                                          "hidden_fails", "seed_fails",
                                          "probe_fail", "asan"])
        w.writeheader()
        for r in a1_fail:
            w.writerow({k: r.get(k, "") for k in w.fieldnames})
    print(f"rows={len(rows)} pass={sum(r['final']=='PASS' for r in rows)} "
          f"fail={sum(r['final']=='FAIL' for r in rows)} "
          f"missing={sum(r['status']=='missing' for r in rows)}")
    for r in rows:
        print(f"{r['task']} {r['arm']} run{r['replicate']}: {r['final']} "
              f"(visible={r['visible']}, hidden={r['hidden']}, seeds={r['seeds_clean']}/20, "
              f"probe={r['probe_fail']}, asan={r['asan']})", flush=True)
    print(f"A1 failures queued for repair: {len(a1_fail)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
