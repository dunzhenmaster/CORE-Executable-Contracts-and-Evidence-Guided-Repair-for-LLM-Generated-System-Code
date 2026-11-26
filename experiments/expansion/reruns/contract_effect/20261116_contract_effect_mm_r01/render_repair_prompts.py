#!/usr/bin/env python3
"""Render the verbatim repair prompt into each A2 repair workspace."""

from __future__ import annotations

import json
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
TEMPLATE = P / "rq6/prompts/repair.md"
HDR = {"T1": "allocator.h", "T3": "syscall.h", "T4": "kernel.h", "T6": "capability.h"}
IMPL = {"T1": "allocator.c", "T3": "syscall.c", "T4": "kernel.c", "T6": "capability.c"}


def main() -> int:
    units = json.loads((BATCH / "repair_units.json").read_text())
    tmpl = TEMPLATE.read_text()
    for u in units:
        d = Path(u["repair_dir"])
        task = u["task"]
        text = (tmpl.replace("{DIR}", str(d))
                   .replace("{HDR}", HDR[task])
                   .replace("{IMPL}", IMPL[task]))
        (d / "PROMPT.md").write_text(text)
        print(f"wrote {d/'PROMPT.md'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
