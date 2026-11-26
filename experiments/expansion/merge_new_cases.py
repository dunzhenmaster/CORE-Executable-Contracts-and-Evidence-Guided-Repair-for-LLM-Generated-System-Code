#!/usr/bin/env python3
"""Append the adjudicated P041-P043 rows to cases.csv.

Coder A rows are in /tmp/new_rows.py (produced by the first coding pass).
Coder B (v4-pro) rows are summarized here as the adjudication deltas; the notes
record which fields changed and why.
"""
import csv, io, shutil, sys
sys.path.insert(0, "/tmp")
from new_rows import rows as raw_a

CSV = "own_case_allocator/cases.csv"
existing = list(csv.DictReader(open(CSV, encoding="utf-8")))
fields = list(existing[0].keys())
a = [next(csv.DictReader(io.StringIO(line), fieldnames=fields)) for line in raw_a]
by_id = {r["id"]: r for r in a}

p41 = by_id["P041"]
p41["trigger_condition"] = "composed_features;malformed_input"
p41["test_escape_reason"] = "visible_tests_too_narrow"
p41["coder_notes"] += (" 第二编码（v4-pro，独立上下文）复核：first divergence 为 allocator.c:174-175 的 "
    "alignment >= 2*sizeof(uintptr_t) 拒绝合法对齐 8；free 的双邻居合并漏更新 prev->s.next"
    "（allocator.c:227-231）是内容损坏与 free 链表成环/挂死的直接机制。裁决：trigger 增加 "
    "malformed_input（malloc(0) 分支）；escape 去掉 no_hidden_composition_test（R11：隐藏组合测试存在且命中）。")

p42 = by_id["P042"]
p42["runtime_manifestation"] = "wrong_output"
p42["trigger_condition"] = "composed_features;malformed_input"
p42["technical_mechanism"] = "incorrect_assumption;out_of_bounds_access"
p42["generation_root_cause"] = "misunderstood_spec;missing_corner_case"
p42["coder_notes"] += (" 第二编码（v4-pro）复核：cap_read(b,h) 返回 -CAP_EPERM 而非 -CAP_EINVAL，"
    "根因是 cap_lookup（capability.c:50-59）的 slot/gen 解码不含任务号。裁决：manifestation 取 "
    "wrong_output（R4：只观测到错误返回码，未观测跨主体数据读写，security_violation 属推断）；"
    "mechanism 取 incorrect_assumption（对句柄身份的错误假设）而非 incorrect_ownership；"
    "root cause 补 missing_corner_case（负句柄 -1 的下标边界缺口）；trigger 保留 composed+malformed。")

p43 = by_id["P043"]
p43["runtime_manifestation"] = "data_corruption;security_violation"
p43["first_divergence_point"] = ("cap_revoke(a, ha) returned 0 while C's transitive handle hc stayed live: "
    "cap_read(c, hc, 0, dst, 8) returned 8 and cap_write(c, hc, 0, src, 8) returned 8 instead of "
    "-CAP_EINVAL; B's direct handle hb was correctly revoked")
p43["coder_notes"] += (" 第二编码（v4-pro）独立复核并用探针观测到 write-through（cap_write(c,hc)=8），"
    "裁决 manifestation 增加 data_corruption；其余字段一致。")

new = [p41, p42, p43]
assert not any(r["id"] in {x["id"] for x in existing} for r in new)
shutil.copy2(CSV, CSV + ".bak_pre_expansion")
with open(CSV, "w", newline="", encoding="utf-8") as f:
    w = csv.DictWriter(f, fieldnames=fields)
    w.writeheader()
    w.writerows(existing + new)
print("appended", [r["id"] for r in new], "total", len(existing) + len(new))
