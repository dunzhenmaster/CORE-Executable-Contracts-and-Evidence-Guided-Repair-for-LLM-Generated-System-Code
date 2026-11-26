#!/usr/bin/env python3
"""Materialize the 15-suite x 5-replicate GLM-5.3-flash rerun batch.

Each unit gets ONLY the thin three-piece task set (SPEC.md, header, test_visible.c),
mirroring the original generation protocol.  The implementation file is written by
the generation agent, never copied from the repo's reference/ tree.
"""
import hashlib
import json
import shutil
from pathlib import Path

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = ROOT / "experiments/expansion/reruns/all_suites/20261115_glm53flash_r01"

# suite id, source dir, header, implementation filename, probe mode, hidden seed scan
SUITES = [
    ("T1_allocator",       "own_case_allocator",    "allocator.h", "allocator.c", "none",  True),
    ("T2_scheduler",       "own_case_scheduler",    "scheduler.h", "scheduler.c", "old",   True),
    ("T3_syscall",         "own_case_syscall",      "syscall.h",   "syscall.c",   "old",   True),
    ("T4_concurrency",     "own_case_concurrency",  "kernel.h",    "kernel.c",    "old",   True),
    ("T5_devdrv",          "own_case_devdrv",       "cachedev.h",  "cachedev.c",  "old",   True),
    ("T5thin_devdrv",      "own_case_devdrv_thin",  "cachedev.h",  "cachedev.c",  "old",   True),
    ("T6_capability",      "own_case_capability",   "capability.h","capability.c","g_bad",True),
    ("T7_wmem",            "own_case_wmem",         "wmem.h",      "wmem.c",      "old",   True),
    ("T8_bootloader",      "own_case_bootloader",   "boot.h",      "boot.c",      "new",   False),
    ("T9_filesystem",      "own_case_filesystem",   "fs.h",        "fs.c",        "new",   False),
    ("T10_netstack",       "own_case_netstack",     "net.h",       "net.c",       "new",   False),
    ("T11_hwctl",          "own_case_hwctl",        "hc.h",        "hc.c",        "new",   False),
    ("T12_compiler",       "own_case_compiler",     "as.h",        "as.c",        "new",   False),
    ("T13_runtime",        "own_case_runtime",      "vm.h",        "vm.c",        "new",   False),
    ("T14_database",       "own_case_database",     "db.h",        "db.c",        "new",   True),
]

REPLICATES = [f"replicate-{i:02d}" for i in range(1, 6)]


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def main() -> None:
    units_dir = BATCH / "units"
    units_dir.mkdir(parents=True, exist_ok=True)
    manifest = []
    for suite, src_dir, header, impl, probe, scan in SUITES:
        task_src = ROOT / src_dir / "task"
        for rep in REPLICATES:
            unit = units_dir / suite / rep
            task_dst = unit / "task"
            task_dst.mkdir(parents=True, exist_ok=True)
            for name in ("SPEC.md", header, "test_visible.c"):
                shutil.copy2(task_src / name, task_dst / name)
            # Never copy a .c implementation into task/: allocator's task/ contains
            # the old reference implementation, which would leak the oracle.
            assert not (task_dst / impl).exists(), f"oracle leak in {task_dst}"
            manifest.append({
                "suite": suite,
                "source_dir": src_dir,
                "replicate": rep,
                "unit_dir": str(unit),
                "header": header,
                "impl": impl,
                "probe": probe,
                "seed_scan": scan,
                "task_files": {
                    n: sha256(task_dst / n)
                    for n in ("SPEC.md", header, "test_visible.c")
                },
            })
    (BATCH / "units.tsv").write_text(
        "suite\treplicate\tunit_dir\theader\timpl\tprobe\tseed_scan\n"
        + "\n".join(
            f"{m['suite']}\t{m['replicate']}\t{m['unit_dir']}\t{m['header']}\t"
            f"{m['impl']}\t{m['probe']}\t{int(m['seed_scan'])}"
            for m in manifest
        )
        + "\n"
    )
    (BATCH / "units_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"created {len(manifest)} units under {units_dir}")


if __name__ == "__main__":
    main()
