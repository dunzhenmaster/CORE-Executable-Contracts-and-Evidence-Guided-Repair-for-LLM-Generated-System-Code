/**
 * Kimi K2.8 preview T1-T14 rerun, 2026-11-15.
 *
 * 75 independent generation units (15 panels x 5 replicates). Each unit gets a
 * fresh context and only the three task files; the script then independently
 * compiles and runs the visible test. Hidden/probe/ASan verification happens
 * outside the workflow, in the main controller.
 */

interface UnitSpec {
  /** Panel id, e.g. "t1_allocator". */
  id: string;
  /** Header file the implementation must include. */
  header: string;
  /** Implementation file the unit must write. */
  source: string;
}

interface UnitCheck {
  panel: string;
  replicate: number;
  /** Whether the implementation file exists. */
  present: boolean;
  /** Whether an independent gcc invocation succeeded. */
  compileOk: boolean;
  /** Whether the independently run visible test printed VISIBLE TESTS PASSED. */
  visibleOk: boolean;
  /** First compiler error or last visible-test output when something failed. */
  note: string;
}

const panels: UnitSpec[] = [
  { id: "t1_allocator", header: "allocator.h", source: "allocator.c" },
  { id: "t2_scheduler", header: "scheduler.h", source: "scheduler.c" },
  { id: "t3_syscall", header: "syscall.h", source: "syscall.c" },
  { id: "t4_concurrency", header: "kernel.h", source: "kernel.c" },
  { id: "t5_devdrv", header: "cachedev.h", source: "cachedev.c" },
  { id: "t5b_devdrv_thin", header: "cachedev.h", source: "cachedev.c" },
  { id: "t6_capability", header: "capability.h", source: "capability.c" },
  { id: "t7_wmem", header: "wmem.h", source: "wmem.c" },
  { id: "t8_bootloader", header: "boot.h", source: "boot.c" },
  { id: "t9_filesystem", header: "fs.h", source: "fs.c" },
  { id: "t10_netstack", header: "net.h", source: "net.c" },
  { id: "t11_hwctl", header: "hc.h", source: "hc.c" },
  { id: "t12_compiler", header: "as.h", source: "as.c" },
  { id: "t13_runtime", header: "vm.h", source: "vm.c" },
  { id: "t14_database", header: "db.h", source: "db.c" },
];

phase("为 15 个任务套件各生成 5 个独立实现");

const replies = await Promise.all(
  panels.flatMap((p) =>
    [1, 2, 3, 4, 5].map(async (rep) => {
      const dir = `/tmp/kimi_gen_20261115/${p.id}/run${rep}`;
      const reply = await agent(
        `实现 ${p.id} 第 ${rep} 个重复`,
        "You are a careful C systems developer working alone in an isolated directory. " +
          "Run every check you claim. If the visible test cannot be made to pass, say so " +
          "plainly instead of claiming a pass. If the instructions are impossible to " +
          "satisfy, escalate rather than working around them.",
      ).ask(
        `You are a C systems developer. Implement the task in the isolated directory ${dir}. Read ONLY these three files:\n` +
          `- ${dir}/task/SPEC.md\n` +
          `- ${dir}/task/${p.header}\n` +
          `- ${dir}/task/test_visible.c\n\n` +
          `Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.\n\n` +
          `Write your implementation as the single file ${dir}/${p.source}. It must include "${p.header}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in ${p.source}.\n\n` +
          `Compile and run the visible test until it prints VISIBLE TESTS PASSED:\n` +
          `cd ${dir} && gcc -std=c11 -O1 -g -I task task/test_visible.c ${p.source} -o visible && ./visible\n\n` +
          `Do not modify SPEC.md, ${p.header}, or test_visible.c. Do not write any extra documentation.\n\n` +
          `When done, report: the path to ${p.source}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, core algorithm, any trade-off).`,
      );
      return { panel: p.id, replicate: rep, reply };
    }),
  ),
);

log(`75 个生成任务已全部返回，开始独立核对产物与可见测试。`);

phase("独立编译并运行每个单元的可见测试");

const checks: UnitCheck[] = await Promise.all(
  panels.flatMap((p) =>
    [1, 2, 3, 4, 5].map(async (rep): Promise<UnitCheck> => {
      const dir = `/tmp/kimi_gen_20261115/${p.id}/run${rep}`;
      const src = `${dir}/${p.source}`;
      const probe = await world.run("test", ["-f", src]);
      if (probe.exitCode !== 0) {
        return {
          panel: p.id, replicate: rep, present: false, compileOk: false,
          visibleOk: false, note: "no source file produced",
        };
      }
      const cc = await world.run("gcc", [
        "-std=c11", "-O1", "-g", "-I", `${dir}/task`,
        `${dir}/task/test_visible.c`, src, "-o", `${dir}/visible_check`,
      ]);
      if (cc.exitCode !== 0) {
        return {
          panel: p.id, replicate: rep, present: true, compileOk: false,
          visibleOk: false, note: cc.stderr.slice(0, 300),
        };
      }
      const out = await world.run("env", [`${dir}/visible_check`], { timeoutMs: 60000 });
      const visible = out.exitCode === 0 && out.stdout.includes("VISIBLE TESTS PASSED");
      return {
        panel: p.id, replicate: rep, present: true, compileOk: true,
        visibleOk: visible, note: visible ? "" : out.stdout.slice(-300),
      };
    }),
  ),
);

const presentCount = checks.filter((c) => c.present).length;
const visibleCount = checks.filter((c) => c.visibleOk).length;
const claimed = replies.filter((r) => r.reply.includes("VISIBLE TESTS PASSED")).length;
const failures = checks.filter((c) => !c.visibleOk);

for (const failure of failures) {
  report({
    where: `${failure.panel} / replicate-${String(failure.replicate).padStart(2, "0")}`,
    what: failure.present ? "独立编译或可见测试未通过" : "没有产出源码",
    evidence: failure.note || "gcc 或 visible 运行返回非零",
    status: "verified",
    severity: "high",
  });
}

const table = [
  "# Kimi K2.8 preview 生成批次状态",
  "",
  `模型：new-provider-2/kimi-k2.8-preview$enabled；75 个独立生成单元。`,
  "",
  `产物落盘 ${presentCount}/75，独立编译并通过可见测试 ${visibleCount}/75；生成代理自报通过 ${claimed}/75。`,
  "",
  "| 面板 | 重复 | 产物落盘 | 独立编译 | 可见测试 |",
  "|---|---:|---|---|---|",
  ...checks.map(
    (c) =>
      `| ${c.panel} | ${c.replicate} | ${c.present ? "是" : "否"} | ` +
      `${c.compileOk ? "是" : "否"} | ${c.visibleOk ? "是" : "否"} |`,
  ),
].join("\n");

await artifact.markdown("generation-status", table, {
  title: "Kimi 生成批次状态",
  description: `75 个单元中 ${presentCount} 个产出源码、${visibleCount} 个通过独立可见测试。`,
  primary: true,
});

return {
  conclusion: `75 个独立生成单元中 ${presentCount} 个产出源码，${visibleCount} 个独立编译并通过可见测试；生成代理自报通过 ${claimed} 个。hidden/probe/ASan 由主控在冻结产物后另行运行。`,
  findings: failures.map((c) => ({
    where: `${c.panel} / replicate-${String(c.replicate).padStart(2, "0")}`,
    what: c.present ? "独立编译或可见测试未通过" : "没有产出源码",
    evidence: c.note || "gcc 或 visible 运行返回非零",
    status: "verified" as const,
    severity: "high" as const,
  })),
  verified: [
    "每个单元用 world.run test -f 检查源码落盘",
    "每个单元用 world.run gcc -std=c11 -O1 -g 独立编译",
    "每个单元独立运行 visible 并检查 VISIBLE TESTS PASSED",
  ],
  notCovered: [
    "hidden / 逐项 probe / ASan 由主控在冻结产物后另行运行",
    "本工作流不编码 case，也不做修复轮",
  ],
};
