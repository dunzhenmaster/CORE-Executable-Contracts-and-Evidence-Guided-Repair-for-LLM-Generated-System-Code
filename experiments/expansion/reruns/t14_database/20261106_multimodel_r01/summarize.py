#!/usr/bin/env python3
"""Summarise the 2026-11-06 multi-model T14 rerun into REPORT.md."""

from __future__ import annotations

import csv
import math
from collections import Counter, OrderedDict
from pathlib import Path

BATCH = Path(__file__).resolve().parent
PANEL_ORDER = [
    ("deepseek--deepseek-flash--max", "deepseek-flash（原始，重验）"),
    ("openai--gpt-6-astra--max", "gpt-6-astra"),
    ("openai--gpt-5.6-terra--max", "gpt-5.6-terra"),
    ("new-provider--gemini-4-argon--enabled", "gemini-4-argon"),
]

# fault family -> probe names that trigger it
FAMILIES = OrderedDict([
    ("badsum 探针（任一项）", ("badsum_open", "badsum_next")),
    ("截断镜像", ("torn_open", "torn_prefix")),
    ("事务号复用", ("recover_next_txn",)),
    ("已提交前缀恢复", ("recover_open", "recover_only_committed")),
    ("重复 open", ("open_double",)),
    ("重复 close", ("close_twice",)),
    ("删除不存在的 key", ("delete_absent",)),
    ("容量原子性", ("efull_begin", "efull_commit", "efull_image", "efull_active",
                  "efull_rollback", "log_prepare", "enospc_commit",
                  "enospc_image", "enospc_rollback", "capacity_reopen")),
    ("短/空输出缓冲", ("short_out_cap", "null_out")),
])


def fisher_two_sided(a: int, b: int, c: int, d: int) -> float:
    n1, n2 = a + b, c + d
    total = n1 + n2
    row1 = a + c
    lo, hi = max(0, row1 - n2), min(row1, n1)

    def prob(x: int) -> float:
        return (math.comb(n1, x) * math.comb(n2, row1 - x)) / math.comb(total, row1)

    observed = prob(a)
    return sum(p for x in range(lo, hi + 1) if (p := prob(x)) <= observed + 1e-12)


def names(value: str) -> set[str]:
    out = set()
    for chunk in value.split(";"):
        chunk = chunk.strip()
        if chunk:
            out.add(chunk.split(":")[0].strip())
    return out


def has_badsum(r: dict) -> bool:
    n = names(r["probe_failures"])
    return {"badsum_open", "badsum_next"} <= n


def broad_recovery_broken(r: dict) -> bool:
    return bool(names(r["probe_failures"]) & {"recover_open", "recover_only_committed"})


def selective_p050(r: dict) -> bool:
    """坏校验和尾部失败，但正常已提交前缀可恢复：原 P050 的窄定义。"""
    return has_badsum(r) and not broad_recovery_broken(r)


def rate(group: list[dict], family: tuple[str, ...]) -> str:
    hits = sum(1 for r in group if names(r["probe_failures"]) & set(family))
    return f"{hits}/{len(group)}"


def main() -> None:
    rows = list(csv.DictReader((BATCH / "results.csv").open()))
    grouped: dict[str, list[dict]] = OrderedDict()
    for panel, label in PANEL_ORDER:
        # missing artifacts are infrastructure failures, excluded from denominators
        grouped[label] = [r for r in rows
                          if r["panel"] == panel and r["final_status"] != "missing"]
    missing = [r for r in rows if r["final_status"] == "missing"]

    lines = [
        "# T14 database 跨模型复跑结果",
        "",
        "批次 `20261106_multimodel_r01`。每个面板 5 个独立重复；原始 DeepSeek 的 5 个归档产物只重新验证、未重新生成。",
        "判定：可见测试通过、但 hidden / 73 项 probe / ASan-UBSan 至少一项失败 = `escaped`。",
        "",
        "## 模型与来源",
        "",
        "| 面板 | 模型 ID | 推理档 | 来源 |",
        "|---|---|---|---|",
        "| deepseek-flash（原始，重验） | `deepseek/deepseek-flash` | `max` | 原始归档，未重新生成 |",
        "| gpt-6-astra | `openai/gpt-6-astra` | `max` | 2026-11-06 新生成 |",
        "| gpt-5.6-terra | `openai/gpt-5.6-terra` | `max` | 2026-11-06 新生成 |",
        "| gemini-4-argon | `new-provider/gemini-4-argon` | `enabled`（该模型无更多档位） | 2026-11-06 新生成 |",
        "",
        "Anthropic 系列按用户同日指示排除。`replicate-01..05` 是独立上下文，不是采样器 seed。",
        "",
        "## 汇总",
        "",
        "| 面板 | escaped | hidden 通过 | probe 通过 | ASan/UBSan 干净 |",
        "|---|---|---|---|---|",
    ]
    summary = {}
    for label, group in grouped.items():
        n = len(group)
        esc = sum(r["final_status"] == "escaped" for r in group)
        hid = sum(r["hidden_ok"] == "True" for r in group)
        prb = sum(r["probe_ok"] == "True" for r in group)
        asn = sum(r["asan_ok"] == "True" for r in group)
        summary[label] = (esc, n)
        lines.append(f"| {label} | {esc}/{n} | {hid}/{n} | {prb}/{n} | {asn}/{n} |")

    if missing:
        lines += ["", "未计入分母的基础设施失败："]
        for r in missing:
            lines.append(f"- {r['panel']} replicate-{r['replicate']}：{r['note'] or '未产出 db.c'}")

    lines += ["", "## 故障族频次（probe 逐项，命中任一项即计）", "",
              "| 故障族 | " + " | ".join(grouped) + " |",
              "|---|" + "---|" * len(grouped)]
    for fam, probes in FAMILIES.items():
        lines.append(f"| {fam} | " + " | ".join(rate(g, probes) for g in grouped.values()) + " |")

    lines += ["", "## 逐重复", "",
              "| 面板 | 重复 | 状态 | hidden 失败项 | probe 失败项 |",
              "|---|---|---|---|---|"]
    for label, group in grouped.items():
        for r in sorted(group, key=lambda x: int(x["replicate"])):
            prb = r["probe_failures"] or "—"
            if len(prb) > 220:
                prb = prb[:220] + "…"
            lines.append(f"| {label} | {r['replicate']:>2} | {r['final_status']} | "
                         f"{r['hidden_failures'] or '—'} | {prb} |")

    lines += ["", "## P050 的两种读法", "",
              "`badsum_*` 探针失败不等于 P050 本身：如果正常已提交前缀也打不开，失败是更宽的恢复故障。",
              "选择性 P050 = `badsum_open`/`badsum_next` 失败，且 `recover_open`/`recover_only_committed` 通过。",
              "",
              "| 面板 | 任一 badsum 失败 | 选择性 P050 | 正常前缀恢复失败 |",
              "|---|---|---|---|"]
    for label, group in grouped.items():
        any_badsum = sum(has_badsum(r) for r in group)
        selective = sum(selective_p050(r) for r in group)
        broad = sum(broad_recovery_broken(r) for r in group)
        n = len(group)
        lines.append(f"| {label} | {any_badsum}/{n} | {selective}/{n} | {broad}/{n} |")

    lines += ["", "## 与原始 DeepSeek 的探索性比较（选择性 P050）", "",
              "小样本、未校正多重比较，p 值仅作方向参考。", "",
              "| 面板 | 选择性 P050 | Fisher 双侧 p（vs 原始 DeepSeek） |",
              "|---|---|---|"]
    base_label = list(grouped)[0]
    base_hits = sum(selective_p050(r) for r in grouped[base_label])
    base_n = len(grouped[base_label])
    for label, group in list(grouped.items())[1:]:
        hits = sum(selective_p050(r) for r in group)
        n = len(group)
        p = fisher_two_sided(base_hits, base_n - base_hits, hits, n - hits)
        lines.append(f"| {label} | {hits}/{n} | {p:.3f} |")

    lines += ["", "## 机制定位（抽样源文件）", "",
              "- **DeepSeek** `replicate-01/db.c:205-206`：`entry_sum(e) != get_u32le(e + 36)` 直接 `return -DB_ECORRUPT`，所以坏校验和尾部被当成整库损坏；正常未提交尾部可以打开（`recover_open` 通过）。",
              "- **gpt-6-astra** `replicate-01/db.c:231`：`image_len < DB_IMAGE_BYTES` 直接 `-DB_EINVAL`，因此拒绝截断镜像；坏校验和与正常前缀都能正确处理。",
              "- **gpt-5.6-terra** `replicate-01/db.c:401`：同样是 `image_len < DB_IMAGE_BYTES` → `-DB_EINVAL`；坏校验和多数能正确停在有效前缀。",
              "- **gemini-4-argon** `replicate-03/db.c:285,340`：日志扫描结束时若 `current_tx != 0` 直接 `-DB_ECORRUPT`，即把“末尾有未提交事务”当成损坏；它连正常的已提交前缀都打不开，所以 `badsum_*` 的失败不能归到 P050 的窄定义。",
              "",
              "## 解读与限制", "",
              "1. **19/19 有效产物都逃逸**（5 DeepSeek + 5 astra + 5 terra + 4 gemini），但“逃逸”的构成不同：没有模型产出一个四项全绿的实现，可见测试对这批隐藏要求没有区分力。",
              "2. **原始 P050 不是跨模型普遍现象**：DeepSeek 5/5，terra 1/5，astra 0/5，gemini 0/4（gemini 是更宽的恢复失败）。P050 的窄结论应限定在 DeepSeek 面板。",
              "3. **真正跨模型普遍的是另外四类**：重复 `open` 19/19、恢复后事务号复用 19/19、截断镜像 18/19、短/空输出缓冲 16/19。这四类行为只写在 `harness/requirements.md`，不在生成代理可见的 `SPEC.md`/`db.h`/`test_visible.c` 里；因此这批复跑支持的是“未写明的行为是逃逸集中区”，而不是“这些模型不会写数据库”。",
              "4. 小样本、每面板 5 个独立上下文而非采样 seed；未校正多重比较；gemini 少 1 个有效重复；Anthropic 未测；训练数据污染无法排除。",
              "5. 如果要比较模型能力本身，而不是“薄规格下能猜中多少隐藏要求”，下一步应给这些模型跑 CORE 臂（完整 `contract.md`）；当前批次只是 baseline 臂的跨模型复跑。",
              "",
              "## 正对照", "",
              "官方参考实现 `own_case_database/reference/db.c` 冻结为 `control/reference/run1/db.c`（SHA-256 `8ce68e5e…`）后，同一套件结果为 visible PASS、hidden PASS、`0/73 PROBE CHECK(S) FAILED`、ASan/UBSan clean。说明闸门本身可达全绿，上面的逃逸不是测试环境错误。",
              ""]

    lines += ["", "## 产物", "",
              "- `results.csv`：逐产物 SHA-256、四项判定、失败项名单",
              "- `MANIFEST.json`：模型面板、输入与 harness 哈希、闸门定义",
              "- `units/<model>/replicate-0N/attempt-01/db.c`：冻结产物",
              "- `verification/<model>/replicate-0N/`：visible / hidden / probe / asan 的原始 stdout、stderr",
              "- `PREREG.md`、`PROMPT.md`、`DEVIATIONS.md`：事前口径与偏离",
              ""]

    (BATCH / "REPORT.md").write_text("\n".join(lines))
    print((BATCH / "REPORT.md").read_text())


if __name__ == "__main__":
    main()
