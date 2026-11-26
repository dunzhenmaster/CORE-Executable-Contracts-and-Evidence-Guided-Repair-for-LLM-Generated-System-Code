#!/usr/bin/env python3
"""Summarize the 20261115 GLM-5.3-flash rerun against the historical baselines."""
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

BATCH = Path(__file__).resolve().parent
SUITE_ORDER = [
    "T1_allocator", "T2_scheduler", "T3_syscall", "T4_concurrency",
    "T5_devdrv", "T5thin_devdrv", "T6_capability", "T7_wmem",
    "T8_bootloader", "T9_filesystem", "T10_netstack", "T11_hwctl",
    "T12_compiler", "T13_runtime", "T14_database",
]
# Historical thin-prompt baseline, per suite: escaped count / 5 and the source model.
HISTORY = {
    "T1_allocator":   (5, "glm-5.3-flash（2026-10-13, run3–7, P003–P013）"),
    "T2_scheduler":   (5, "glm-5.3-flash（P015–P024）"),
    "T3_syscall":     (4, "glm-5.3-flash（P025–P030, run5 干净）"),
    "T4_concurrency": (4, "glm-5.3-flash（P031–P036, run5 干净）"),
    "T5_devdrv":      (1, "glm-5.3-flash（P037）"),
    "T5thin_devdrv":  (0, "glm-5.3-flash（负对照, 5/5 干净）"),
    "T6_capability":  (1, "deepseek-flash（P039）"),
    "T7_wmem":        (1, "deepseek-flash（P040）"),
    "T8_bootloader":  (5, "deepseek-flash（P044）"),
    "T9_filesystem":  (5, "deepseek-flash（P045, T9b rename 套件）"),
    "T10_netstack":   (5, "deepseek-flash（P046）"),
    "T11_hwctl":      (5, "deepseek-flash（P047）"),
    "T12_compiler":   (5, "deepseek-flash（P048）"),
    "T13_runtime":    (4, "deepseek-flash（P049, run5 干净）"),
    "T14_database":   (5, "deepseek-flash（P050）"),
}


def load_rows(path: Path):
    rows = []
    with path.open(newline="") as fh:
        for row in csv.DictReader(fh):
            for key in ("hidden_failures", "probe_failures", "seed_failures",
                        "seed_failure_names", "compile_errors", "notes"):
                raw = row.get(key, "")
                try:
                    row[key] = json.loads(raw) if raw else ([] if key != "compile_errors" else {})
                except json.JSONDecodeError:
                    row[key] = raw
            for key in ("visible", "hidden_default", "asan_clean", "escaped", "clean"):
                row[key] = str(row.get(key, "")).lower() == "true"
            for key in ("seed_scan", "probe"):
                v = str(row.get(key, "")).strip().lower()
                row[key] = None if v in ("", "none") else v == "true"
            rows.append(row)
    return rows


def pct(n, d):
    return f"{n}/{d}" if d else "NA"


def main():
    rows = load_rows(BATCH / "results.csv")
    units = [r for r in rows if r["replicate"] != "control-reference"]
    controls = [r for r in rows if r["replicate"] == "control-reference"]

    by_suite = defaultdict(list)
    for r in units:
        by_suite[r["suite"]].append(r)

    lines = []
    lines.append("# 汇总：15 套件 × GLM 5.3 flash 复跑\n")
    lines.append("判定：visible 通过且 hidden 默认 / rng 1–20 / probe / ASan 全过 = clean；"
                 "visible 通过但任一检查失败 = escaped。\n")
    lines.append("| 套件 | 有效/5 | visible | escaped | clean | hidden 默认过 | seed scan 过 | probe 过 | ASan 干净 | 历史 escaped | 历史来源 |")
    lines.append("|---|---|---|---|---|---|---|---|---|---|---|")
    totals = Counter()
    for suite in SUITE_ORDER:
        ss = by_suite.get(suite, [])
        n = len(ss)
        vis = sum(r["visible"] for r in ss)
        esc = sum(r["escaped"] for r in ss)
        clean = sum(r["clean"] for r in ss)
        hid = sum(r["hidden_default"] for r in ss)
        scan_rows = [r for r in ss if r["seed_scan"] is not None]
        scan = sum(bool(r["seed_scan"]) for r in scan_rows)
        probe_rows = [r for r in ss if r["probe"] is not None]
        probe = sum(bool(r["probe"]) for r in probe_rows)
        asan = sum(r["asan_clean"] for r in ss)
        hist, src = HISTORY[suite]
        lines.append(f"| {suite} | {n}/5 | {pct(vis, n)} | **{pct(esc, n)}** | {pct(clean, n)} | "
                     f"{pct(hid, n)} | {pct(scan, len(scan_rows)) if scan_rows else 'NA'} | "
                     f"{pct(probe, len(probe_rows)) if probe_rows else 'NA'} | {pct(asan, n)} | "
                     f"{hist}/5 | {src} |")
        totals["n"] += n
        totals["vis"] += vis
        totals["esc"] += esc
        totals["clean"] += clean
        totals["hid"] += hid
        totals["asan"] += asan
    lines.append(f"| **合计** | **{totals['n']}/75** | **{pct(totals['vis'], totals['n'])}** | "
                 f"**{pct(totals['esc'], totals['n'])}** | **{pct(totals['clean'], totals['n'])}** | "
                 f"**{pct(totals['hid'], totals['n'])}** | — | — | "
                 f"**{pct(totals['asan'], totals['n'])}** | **{sum(v[0] for v in HISTORY.values())}/75** | — |")

    lines.append("\n## 逐单元失败项\n")
    lines.append("| 套件 | 重复 | hidden 失败项 | probe 失败项 | seed 失败数 | seed 独有失败项 | ASan |")
    lines.append("|---|---|---|---|---|---|---|")
    for suite in SUITE_ORDER:
        for r in sorted(by_suite.get(suite, []), key=lambda x: x["replicate"]):
            hf = ", ".join(map(str, r["hidden_failures"])) or "—"
            pf = ", ".join(map(str, r["probe_failures"])) or "—"
            sf = len(r["seed_failures"]) if isinstance(r["seed_failures"], list) else r["seed_failures"]
            sfn = ", ".join(map(str, r.get("seed_failure_names", []))) or "—"
            lines.append(f"| {suite} | {r['replicate']} | {hf} | {pf} | {sf}/20 | {sfn} | "
                         f"{'clean' if r['asan_clean'] else 'DIAG'} |")

    lines.append("\n## 失败项频次（按套件）\n")
    for suite in SUITE_ORDER:
        ss = by_suite.get(suite, [])
        hc = Counter()
        pc = Counter()
        for r in ss:
            for name in r["hidden_failures"]:
                hc[name] += 1
            for name in r["probe_failures"]:
                pc[name] += 1
        if hc or pc:
            lines.append(f"### {suite}\n")
            if hc:
                lines.append("- hidden: " + ", ".join(f"`{k}`×{v}" for k, v in hc.most_common()))
            if pc:
                lines.append("- probe: " + ", ".join(f"`{k}`×{v}" for k, v in pc.most_common()))
            lines.append("")

    lines.append("\n## 正对照\n")
    lines.append("| 套件 | visible | hidden | seed scan | probe | ASan |")
    lines.append("|---|---|---|---|---|---|")
    by_ctrl = {r["suite"]: r for r in controls}
    for suite in SUITE_ORDER:
        r = by_ctrl.get(suite)
        if not r:
            continue
        lines.append(f"| {suite} | {int(r['visible'])} | {int(r['hidden_default'])} | "
                     f"{'NA' if r['seed_scan'] is None else int(r['seed_scan'])} | "
                     f"{'NA' if r['probe'] is None else int(r['probe'])} | {int(r['asan_clean'])} |")

    out = BATCH / "SUMMARY.md"
    out.write_text("\n".join(lines) + "\n")
    print(out)
    print("\n".join(lines[:20]))


if __name__ == "__main__":
    main()
