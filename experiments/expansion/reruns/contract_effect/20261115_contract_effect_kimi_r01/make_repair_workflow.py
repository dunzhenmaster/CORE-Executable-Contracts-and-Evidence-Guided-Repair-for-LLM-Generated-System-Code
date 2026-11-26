#!/usr/bin/env python3
"""Emit the A2 repair workflow (only A1 gate failures, one model)."""

import json
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01"
SLUG = "kimi-k28-preview"

units = json.loads((BATCH / "repair_units.json").read_text())
repair = (P / "rq6/prompts/repair.md").read_text()

hdr = {"T1": "allocator.h", "T3": "syscall.h", "T4": "kernel.h", "T6": "capability.h"}
impl = {"T1": "allocator.c", "T3": "syscall.c", "T4": "kernel.c", "T6": "capability.c"}
records = [{
    "task": u["task"], "run": u["replicate"], "dir": u["repair_dir"],
    "hdr": hdr[u["task"]], "impl": impl[u["task"]],
} for u in units]

script = r'''interface RepairResult {
  /** One sentence naming the root cause. */
  root_cause: string;
  /** Functions changed. */
  functions: string;
  /** Last line printed by the visible test. */
  visible: string;
}

interface Unit {
  /** Task id (T1/T3/T4/T6). */
  task: string;
  /** Independent context id, 1..5. */
  run: number;
  /** Repair working directory. */
  dir: string;
  /** Header filename. */
  hdr: string;
  /** Implementation filename. */
  impl: string;
}

const UNITS: Unit[] = __UNITS__;
const REPAIR_TEMPLATE = __REPAIR__;

function fill(template: string, u: Unit): string {
  return template
    .split("{DIR}").join(u.dir)
    .split("{HDR}").join(u.hdr)
    .split("{IMPL}").join(u.impl);
}

phase("对 A1 未通过隐藏闸门的产物做一轮根因修复");

const results = await Promise.all(
  UNITS.map(async (u) => {
    const r = await agent(`修复 ${u.task} run${u.run}`).ask<RepairResult>(fill(REPAIR_TEMPLATE, u));
    return {
      task: u.task, run: u.run,
      path: `${u.dir}/${u.impl}`,
      root_cause: r.root_cause, functions: r.functions, visible: r.visible,
    };
  }),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;

const table = [
  "# Kimi 契约效应批次：A2 修复自报状态",
  "",
  `模型：new-provider-2/kimi-k2.8-preview$enabled；${UNITS.length} 个修复单元。`,
  "",
  `自报可见测试通过 ${passed}/${UNITS.length}。自报不是证据，主控将逐个冻结并复跑完整闸门。`,
  "",
  "| 任务 | 重复 | 根因 | 改动函数 | 自报可见最后一行 |",
  "|---|---:|---|---|---|",
  ...results.map((r) => `| ${r.task} | ${r.run} | ${r.root_cause.replace(/\|/g, "/")} | ${r.functions.replace(/\|/g, "/")} | ${r.visible.replace(/\|/g, "/")} |`),
].join("\n");

await artifact.markdown("repair-status", table, {
  title: "A2 修复状态",
  description: `${UNITS.length} 个单元中 ${passed} 个自报可见测试通过；完整闸门由主控独立复跑。`,
  primary: true,
});

return {
  conclusion: `${UNITS.length} 个修复单元返回，${passed} 个自报可见测试通过；完整闸门由主控在工作流 terminal 后独立复跑。`,
  units: results,
  verified: ["each repair subagent compiled and ran test_visible.c in its isolated directory"],
  notCovered: ["hidden suite, rng 1..20, probe and ASan are not run inside the workflow"],
};
'''
script = script.replace("__UNITS__", json.dumps(records, ensure_ascii=False, indent=2))
script = script.replace("__REPAIR__", json.dumps(repair, ensure_ascii=False))
out = BATCH / "workflow_repair.dwf.ts"
out.write_text(script)
print("wrote", out, len(script), "bytes")
print("repair units:", len(records))
