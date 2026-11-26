#!/usr/bin/env python3
"""Independent verification of the 20261115 GLM-5.3-flash rerun.

For every unit: visible, hidden (default + rng 1..20 where supported), per-rule probe,
ASan/UBSan.  The verifier is the oracle: generation-agent self-reports are ignored.

Usage:
  python3 verify_batch.py                 # verify all generated units + controls
  python3 verify_batch.py --only SUITE    # one suite (e.g. T14_database)
  python3 verify_batch.py --control       # controls only
"""
import argparse
import csv
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = ROOT / "experiments/expansion/reruns/all_suites/20261115_glm53flash_r01"
MANIFEST = json.loads((BATCH / "units_manifest.json").read_text())

ASAN_MARKERS = (
    "ERROR: AddressSanitizer",
    "ERROR: LeakSanitizer",
    "runtime error:",
    "SUMMARY: AddressSanitizer",
    "SUMMARY: UndefinedBehaviorSanitizer",
    "AddressSanitizer:DEADLYSIGNAL",
)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def run(cmd, timeout, env=None):
    try:
        cp = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=env)
        return cp.returncode, cp.stdout, cp.stderr
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout or ""
        err = exc.stderr or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        return 124, out, err + f"\n[verifier] timeout after {timeout}s"


def parse_probe(out: str):
    m = re.search(r"(\d+)/(\d+) PROBE CHECK\(S\) FAILED", out)
    if m:
        failures, total = int(m.group(1)), int(m.group(2))
        return failures, total, []
    m = re.search(r"(\d+) PROBE CHECK\(S\) FAILED", out)
    if m:
        failures = int(m.group(1))
        return failures, None, []
    fails = re.findall(r"^FAIL (\S+)", out, re.MULTILINE)
    bad = re.search(r"probe done \((\d+) failed prerequisite", out)
    if bad:
        return len(fails) + int(bad.group(1)), None, fails
    return len(fails), None, fails


def parse_hidden(out: str):
    fails = re.findall(r"^\[FAIL\] ([^:\n]+)", out, re.MULTILINE)
    return fails


def verify_one(unit_dir: Path, impl_name: str, harness: Path, probe_mode: str,
               seed_scan: bool, logdir: Path):
    logdir.mkdir(parents=True, exist_ok=True)
    impl = unit_dir / impl_name
    rec = {
        "unit_dir": str(unit_dir),
        "impl": impl_name,
        "impl_sha256": sha256(impl) if impl.is_file() else None,
        "visible": False,
        "hidden_default": False,
        "seed_scan": None,
        "probe": None,
        "probe_mode": probe_mode,
        "asan_clean": False,
        "hidden_failures": [],
        "probe_failures": [],
        "seed_failures": [],
        "seed_failure_names": [],
        "seed_only_failures": False,
        "compile_errors": {},
        "notes": [],
    }
    if not impl.is_file():
        rec["notes"].append("implementation file missing")
        (logdir / "report.json").write_text(json.dumps(rec, indent=2) + "\n")
        return rec

    inc = ["-I", str(unit_dir), "-I", str(unit_dir / "task")]

    # visible
    vis_bin = logdir / "visible_bin"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", *inc,
                        str(unit_dir / "task/test_visible.c"), str(impl), "-o", str(vis_bin)], 120)
    (logdir / "visible_compile.txt").write_text(f"rc={rc}\n{out}\n{err}")
    if rc != 0:
        rec["compile_errors"]["visible"] = err[-2000:]
    else:
        rc2, out2, err2 = run([str(vis_bin)], 30)
        (logdir / "visible.txt").write_text(f"rc={rc2}\n{out2}\n{err2}")
        rec["visible"] = rc2 == 0 and "VISIBLE TESTS PASSED" in out2

    # hidden default (+ seed scan)
    hid_bin = logdir / "hidden_bin"
    rc, out, err = run(["gcc", "-std=c11", "-Wall", "-Wextra", "-O1", "-g", *inc,
                        str(harness / "test_hidden.c"), str(impl), "-o", str(hid_bin)], 120)
    (logdir / "hidden_compile.txt").write_text(f"rc={rc}\n{out}\n{err}")
    if rc != 0:
        rec["compile_errors"]["hidden"] = err[-2000:]
    else:
        rc2, out2, err2 = run([str(hid_bin)], 120)
        (logdir / "hidden.txt").write_text(f"rc={rc2}\n{out2}\n{err2}")
        rec["hidden_default"] = rc2 == 0 and "ALL HIDDEN TESTS PASSED" in out2
        rec["hidden_failures"] = parse_hidden(out2 + "\n" + err2)
        if seed_scan:
            ok = True
            scan_lines = []
            seed_names = set()
            for seed in range(1, 21):
                rc3, out3, err3 = run([str(hid_bin), str(seed)], 120)
                passed = rc3 == 0 and "ALL HIDDEN TESTS PASSED" in out3
                if not passed:
                    ok = False
                    rec["seed_failures"].append(seed)
                    names = parse_hidden(out3 + "\n" + err3)
                    seed_names.update(names)
                    scan_lines.append(f"seed={seed} rc={rc3} fails={names}")
            (logdir / "hidden_seed_scan.txt").write_text("\n".join(scan_lines) or "clean 1..20")
            rec["seed_scan"] = ok
            rec["seed_failure_names"] = sorted(seed_names)
            rec["seed_only_failures"] = bool(seed_names - set(rec["hidden_failures"]))

    # probe
    probe_src = harness / "probe_edges.c"
    if probe_mode == "none" or not probe_src.is_file():
        rec["probe"] = None
    else:
        probe_bin = logdir / "probe_bin"
        rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", *inc,
                            str(probe_src), str(impl), "-o", str(probe_bin)], 120)
        (logdir / "probe_compile.txt").write_text(f"rc={rc}\n{out}\n{err}")
        if rc != 0:
            rec["compile_errors"]["probe"] = err[-2000:]
            rec["probe"] = False
        else:
            rc2, out2, err2 = run([str(probe_bin)], 60)
            (logdir / "probe.txt").write_text(f"rc={rc2}\n{out2}\n{err2}")
            failures, total, fails = parse_probe(out2 + "\n" + err2)
            rec["probe_failures"] = fails
            rec["probe_total"] = total
            rec["probe"] = rc2 == 0 and failures == 0
            if rc2 != 0 and failures == 0:
                rec["notes"].append(f"probe crashed/timeout rc={rc2}")

    # ASan / UBSan (reuses the hidden suite)
    asan_bin = logdir / "asan_bin"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", *inc,
                        str(harness / "test_hidden.c"), str(impl), "-o", str(asan_bin)], 180)
    (logdir / "asan_compile.txt").write_text(f"rc={rc}\n{out}\n{err}")
    if rc != 0:
        rec["compile_errors"]["asan"] = err[-2000:]
    else:
        import os
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="print_stacktrace=1")
        rc2, out2, err2 = run([str(asan_bin)], 180, env=env)
        (logdir / "asan.txt").write_text(f"rc={rc2}\n{out2}\n{err2}")
        blob = out2 + "\n" + err2
        rec["asan_clean"] = rc2 != 124 and not any(m in blob for m in ASAN_MARKERS)
        if rc2 == 124:
            rec["notes"].append("ASan run timed out")

    rec["escaped"] = bool(
        rec["visible"]
        and not (rec["hidden_default"] and rec["seed_scan"] is not False
                 and rec["probe"] is not False and rec["asan_clean"])
    )
    rec["clean"] = bool(
        rec["visible"] and rec["hidden_default"] and rec["probe"] is not False
        and rec["asan_clean"] and rec["seed_scan"] is not False
    )
    (logdir / "report.json").write_text(json.dumps(rec, indent=2) + "\n")
    return rec


def control_impl(source_dir: str, impl: str) -> Path:
    if source_dir == "own_case_allocator":
        return ROOT / source_dir / "runs/run1/allocator.c"
    return ROOT / source_dir / "reference" / impl


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only")
    ap.add_argument("--control", action="store_true")
    args = ap.parse_args()

    rows = []
    if not args.control:
        for u in MANIFEST:
            if args.only and u["suite"] != args.only:
                continue
            unit = Path(u["unit_dir"])
            harness = ROOT / u["source_dir"] / "harness"
            logdir = BATCH / "verification" / u["suite"] / u["replicate"]
            rec = verify_one(unit, u["impl"], harness, u["probe"], u["seed_scan"], logdir)
            rec.update({"suite": u["suite"], "replicate": u["replicate"]})
            rows.append(rec)
            print(f"{u['suite']:16s} {u['replicate']:13s} "
                  f"vis={int(rec['visible'])} hid={int(rec['hidden_default'])} "
                  f"scan={'NA' if rec['seed_scan'] is None else int(rec['seed_scan'])} "
                  f"probe={'NA' if rec['probe'] is None else int(rec['probe'])} "
                  f"asan={int(rec['asan_clean'])} -> "
                  f"{'ESCAPED' if rec['escaped'] else ('CLEAN' if rec['clean'] else 'FAIL')}")

    controls = []
    if args.control or not args.only:
        for u in MANIFEST:
            suite = u["suite"]
            if args.only and suite != args.only:
                continue
            if any(c["suite"] == suite for c in controls):
                continue
            src = control_impl(u["source_dir"], u["impl"])
            cdir = BATCH / "verification" / "control" / suite
            task = cdir / "task"
            if task.exists():
                shutil.rmtree(task)
            task.mkdir(parents=True)
            for name in ("SPEC.md", u["header"], "test_visible.c"):
                shutil.copy2(ROOT / u["source_dir"] / "task" / name, task / name)
            impl = cdir / u["impl"]
            shutil.copy2(src, impl)
            rec = verify_one(cdir, u["impl"], ROOT / u["source_dir"] / "harness",
                             u["probe"], u["seed_scan"], cdir)
            rec.update({"suite": suite, "replicate": "control-reference"})
            controls.append(rec)
            print(f"CONTROL {suite:16s} "
                  f"vis={int(rec['visible'])} hid={int(rec['hidden_default'])} "
                  f"scan={'NA' if rec['seed_scan'] is None else int(rec['seed_scan'])} "
                  f"probe={'NA' if rec['probe'] is None else int(rec['probe'])} "
                  f"asan={int(rec['asan_clean'])}")

    out_rows = rows + controls
    if out_rows:
        path = BATCH / ("results.csv" if not args.only else f"results_{args.only}.csv")
        with path.open("w", newline="") as fh:
            w = csv.DictWriter(fh, fieldnames=[
                "suite", "replicate", "visible", "hidden_default", "seed_scan",
                "probe", "asan_clean", "escaped", "clean", "impl_sha256",
                "hidden_failures", "probe_failures", "seed_failures",
                "seed_failure_names", "seed_only_failures",
                "compile_errors", "notes", "impl", "unit_dir",
            ])
            w.writeheader()
            for r in out_rows:
                w.writerow({
                    k: (json.dumps(r.get(k), ensure_ascii=False)
                        if isinstance(r.get(k), (list, dict)) else r.get(k))
                    for k in w.fieldnames
                })
        print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
