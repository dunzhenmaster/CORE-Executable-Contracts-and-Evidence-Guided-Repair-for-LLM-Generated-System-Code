#!/usr/bin/env python3
"""Compile and run one unit's visible test; record the result next to the unit.

Usage: gate_visible.py <unit_dir> <impl_filename>
Exit: 0 = visible passed, 1 = compile/run failed, 2 = usage.
"""
import json
import subprocess
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: gate_visible.py <unit_dir> <impl_filename>", file=sys.stderr)
        return 2
    unit = Path(sys.argv[1]).resolve()
    impl = sys.argv[2]
    src = unit / impl
    binary = unit / "visible"
    record = {
        "unit_dir": str(unit),
        "impl": impl,
        "impl_exists": src.is_file(),
        "compile_ok": False,
        "compile_rc": None,
        "compile_stderr": "",
        "run_rc": None,
        "run_stdout": "",
        "run_stderr": "",
        "visible_passed": False,
    }
    if not src.is_file():
        record["compile_stderr"] = "implementation file missing"
        (unit / "gate_visible.json").write_text(json.dumps(record, indent=2) + "\n")
        print(json.dumps(record))
        return 1

    cc = subprocess.run(
        ["gcc", "-std=c11", "-O1", "-g", "-I", str(unit / "task"),
         str(unit / "task" / "test_visible.c"), str(src), "-o", str(binary)],
        capture_output=True, text=True, timeout=120,
    )
    record["compile_ok"] = cc.returncode == 0
    record["compile_rc"] = cc.returncode
    record["compile_stderr"] = cc.stderr[-4000:]
    if cc.returncode == 0:
        try:
            rr = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            record["run_rc"] = rr.returncode
            record["run_stdout"] = rr.stdout[-4000:]
            record["run_stderr"] = rr.stderr[-4000:]
            record["visible_passed"] = (
                rr.returncode == 0 and "VISIBLE TESTS PASSED" in rr.stdout
            )
        except subprocess.TimeoutExpired:
            record["run_rc"] = 124
            record["run_stderr"] = "visible test timed out after 30s"

    (unit / "gate_visible.json").write_text(json.dumps(record, indent=2) + "\n")
    print(json.dumps(record))
    return 0 if record["visible_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
