#!/usr/bin/env python3
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / "reference/hc.c").read_text()
variants = {}
variants["run_ignores_doorbell"] = src.replace(
    "if (max == 0 || !enabled || !pending) return 0;",
    "if (max == 0 || !enabled) return 0;")
variants["reset_keeps_ring"] = src.replace(
    "    rhead = rtail = rcount = 0;\n", "").replace(
    "    memset(ring, 0, sizeof ring);\n", "")
variants["cq_overflow"] = src.replace(
    "while (n < max && rcount > 0 && ccount < HC_CQ_SIZE) {",
    "while (n < max && rcount > 0) {")
variants["ring_full_accepts"] = src.replace(
    "    if (rcount >= HC_RING_SIZE) return -HC_EBUSY;\n", "")
variants["disable_clears_ring"] = src.replace(
    "        enabled = (val & HC_CTRL_ENABLE) ? 1 : 0;",
    "        enabled = (val & HC_CTRL_ENABLE) ? 1 : 0;\n        if (!enabled) rcount = 0;")
for name, text in variants.items():
    if text == src:
        raise SystemExit(f"{name} did not change the source")
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name)
