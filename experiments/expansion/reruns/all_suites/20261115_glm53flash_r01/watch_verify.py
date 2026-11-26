#!/usr/bin/env python3
"""Continuously verify units as their generation gates land.

Runs in the background while the generation workflow is still going.  Writes
verification/<suite>/<replicate>/report.json for each settled unit.  Exits when
all 75 units have a report, or when /tmp/stop_glm_watch exists.
"""
import json
import time
from pathlib import Path

import verify_batch as vb

BATCH = Path(__file__).resolve().parent
STOP = Path("/tmp/stop_glm_watch")


def main() -> int:
    done = set()
    while True:
        if STOP.exists():
            print("stop file present; exiting")
            return 0
        pending = 0
        for u in vb.MANIFEST:
            suite, rep = u["suite"], u["replicate"]
            key = f"{suite}/{rep}"
            if key in done:
                continue
            gate = Path(u["unit_dir"]) / "gate_visible.json"
            report = BATCH / "verification" / suite / rep / "report.json"
            if not gate.exists():
                pending += 1
                continue
            if report.exists():
                done.add(key)
                continue
            rec = vb.verify_one(
                Path(u["unit_dir"]), u["impl"], vb.ROOT / u["source_dir"] / "harness",
                u["probe"], u["seed_scan"], report.parent,
            )
            done.add(key)
            print(f"{time.strftime('%H:%M:%S')} {key}: "
                  f"visible={rec['visible']} hidden={rec['hidden_default']} "
                  f"probe={rec['probe']} seed={rec['seed_scan']} "
                  f"asan={rec['asan_clean']} escaped={rec['escaped']}", flush=True)
        if pending == 0 and len(done) >= len(vb.MANIFEST):
            print("all units verified; exiting")
            return 0
        time.sleep(60)


if __name__ == "__main__":
    raise SystemExit(main())
