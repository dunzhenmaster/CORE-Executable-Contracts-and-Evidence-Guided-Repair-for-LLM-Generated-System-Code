#!/usr/bin/env python3
"""Calibrate the Kimi rerun verifier against each suite's reference implementation.

Builds a fake generation tree under /tmp/kimi_ref_calibration, points the
verifier at it, and runs the exact same gates. Every reference must come out
`clean` (T1 has no probe by design). A calibration failure means the verifier
or a harness has a defect, not that the model under test is bad.
"""

from __future__ import annotations

import shutil
import sys
from pathlib import Path

BATCH = Path(__file__).resolve().parent
sys.path.insert(0, str(BATCH))

import verify_rerun as V  # noqa: E402

REF_ROOT = Path("/tmp/kimi_ref_calibration")
CAL_DIR = BATCH / "calibration"

# T1's canonical correct implementation lives in runs/run1 (no reference/ dir).
REFERENCE_OVERRIDES = {
    "t1_allocator": V.PROJECT / "own_case_allocator/runs/run1/allocator.c",
}


def main() -> int:
    if REF_ROOT.exists():
        shutil.rmtree(REF_ROOT)
    if CAL_DIR.exists():
        shutil.rmtree(CAL_DIR)

    for panel, suite_name, _header, source_name in V.PANELS:
        ref = REFERENCE_OVERRIDES.get(panel, V.PROJECT / suite_name / "reference" / source_name)
        dst = REF_ROOT / panel / "run1" / source_name
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ref, dst)

    V.BATCH = CAL_DIR
    V.UNITS = CAL_DIR / "units"
    V.VERIF = CAL_DIR / "verification"
    V.GEN_ROOT = REF_ROOT
    CAL_DIR.mkdir(parents=True, exist_ok=True)

    bad = 0
    for panel, suite_name, header, source_name in V.PANELS:
        row = V.verify_unit(panel, suite_name, header, source_name, 1)
        ok = row["final_status"] == "clean"
        bad += 0 if ok else 1
        print(f"{panel}: {row['final_status']} (visible={row['visible_ok']}, "
              f"hidden={row['hidden_ok']}, seeds={row['hidden_seed_ok']}, "
              f"probe={row['probe_ok']}, asan={row['asan_ok']}, "
              f"failures={row['hidden_failures'] or row['probe_failures'] or '-'})",
              flush=True)
    print(f"\nCALIBRATION: {'PASS' if bad == 0 else f'{bad} FAILURE(S)'}")
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
