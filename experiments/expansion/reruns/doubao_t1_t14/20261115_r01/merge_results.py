#!/usr/bin/env python3
"""Merge the per-panel verification CSVs into the batch results.csv + MANIFEST.json."""

from __future__ import annotations

import csv
import hashlib
import json
from datetime import datetime, timezone
from pathlib import Path

BATCH = Path(__file__).resolve().parent
PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")

PANELS = [
    ("t1_allocator", "own_case_allocator", "allocator.h", "allocator.c", True),
    ("t2_scheduler", "own_case_scheduler", "scheduler.h", "scheduler.c", True),
    ("t3_syscall", "own_case_syscall", "syscall.h", "syscall.c", True),
    ("t4_concurrency", "own_case_concurrency", "kernel.h", "kernel.c", True),
    ("t5_devdrv", "own_case_devdrv", "cachedev.h", "cachedev.c", True),
    ("t5b_devdrv_thin", "own_case_devdrv_thin", "cachedev.h", "cachedev.c", True),
    ("t6_capability", "own_case_capability", "capability.h", "capability.c", True),
    ("t7_wmem", "own_case_wmem", "wmem.h", "wmem.c", True),
    ("t8_bootloader", "own_case_bootloader", "boot.h", "boot.c", False),
    ("t9_filesystem", "own_case_filesystem", "fs.h", "fs.c", False),
    ("t10_netstack", "own_case_netstack", "net.h", "net.c", False),
    ("t11_hwctl", "own_case_hwctl", "hc.h", "hc.c", False),
    ("t12_compiler", "own_case_compiler", "as.h", "as.c", False),
    ("t13_runtime", "own_case_runtime", "vm.h", "vm.c", False),
    ("t14_database", "own_case_database", "db.h", "db.c", False),
]


def md5(path: Path) -> str:
    return hashlib.md5(path.read_bytes()).hexdigest()


def main() -> int:
    # Read every partial file (some cover two panels), de-duplicate by
    # (panel, replicate), then order by the canonical panel list.
    by_unit: dict[tuple[str, str], dict[str, str]] = {}
    for partial in sorted(BATCH.glob("results_partial_*.csv")):
        with partial.open() as f:
            for row in csv.DictReader(f):
                by_unit[(row["panel"], row["replicate"])] = row
    rows = []
    for panel, _suite, _header, _source, _seeds in PANELS:
        panel_rows = [by_unit[(panel, str(rep))] for rep in range(1, 6)
                      if (panel, str(rep)) in by_unit]
        if len(panel_rows) != 5:
            raise SystemExit(f"{panel}: expected 5 rows, got {len(panel_rows)}")
        rows.extend(panel_rows)

    fields = list(rows[0].keys())
    with (BATCH / "results.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)

    manifest = {
        "batch_id": "20261115_r01",
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "model": "new-provider-2/doubao-seed-evolving",
        "reasoning_variant": "enabled",
        "prompt": "prompt-doubao-panel-01 (English thin prompt, see PROMPT.md)",
        "compiler": "gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0",
        "generation_root": "/tmp/doubao_gen_20261115",
        "panels": [
            {
                "panel": panel,
                "suite": suite,
                "header": header,
                "source": source,
                "seed_supported": seeds,
                "task_md5": {
                    name: md5(PROJECT / suite / "task" / name)
                    for name in ("SPEC.md", header, "test_visible.c")
                },
            }
            for panel, suite, header, source, seeds in PANELS
        ],
        "units": [
            {
                "panel": row["panel"],
                "replicate": row["replicate"],
                "artifact_path": row["artifact_path"],
                "artifact_sha256": row["artifact_sha256"],
                "artifact_bytes": row["artifact_bytes"],
                "final_status": row["final_status"],
            }
            for row in rows
        ],
    }
    (BATCH / "MANIFEST.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False))

    from collections import Counter
    counts = Counter(row["final_status"] for row in rows)
    print(f"rows={len(rows)} status={dict(counts)}")
    print(f"wrote {BATCH / 'results.csv'} and MANIFEST.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
