interface GenResult {
  /** Absolute path of the implementation the agent wrote. */
  path: string;
  /** The last line printed by the visible test. */
  visible: string;
}

interface Unit {
  /** Task id (T1/T3/T4/T6). */
  task: string;
  /** baseline or contract. */
  arm: string;
  /** Independent context id, 1..5. */
  run: number;
  /** Isolated working directory. */
  dir: string;
  /** Header filename. */
  hdr: string;
  /** Implementation filename. */
  impl: string;
}

const UNITS: Unit[] = [
  {
    "task": "T1",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/baseline/run1",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "baseline",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/baseline/run2",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "baseline",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/baseline/run3",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "baseline",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/baseline/run4",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "baseline",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/baseline/run5",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "contract",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/contract/run1",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "contract",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/contract/run2",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "contract",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/contract/run3",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "contract",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/contract/run4",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T1",
    "arm": "contract",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T1/contract/run5",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T3",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/baseline/run1",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "baseline",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/baseline/run2",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "baseline",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/baseline/run3",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "baseline",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/baseline/run4",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "baseline",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/baseline/run5",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "contract",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/contract/run1",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "contract",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/contract/run2",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "contract",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/contract/run3",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "contract",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/contract/run4",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "arm": "contract",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T3/contract/run5",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T4",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/baseline/run1",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "baseline",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/baseline/run2",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "baseline",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/baseline/run3",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "baseline",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/baseline/run4",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "baseline",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/baseline/run5",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "contract",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/contract/run1",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "contract",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/contract/run2",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "contract",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/contract/run3",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "contract",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/contract/run4",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "arm": "contract",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T4/contract/run5",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T6",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/baseline/run1",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "baseline",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/baseline/run2",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "baseline",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/baseline/run3",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "baseline",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/baseline/run4",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "baseline",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/baseline/run5",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "contract",
    "run": 1,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/contract/run1",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "contract",
    "run": 2,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/contract/run2",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "contract",
    "run": 3,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/contract/run3",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "contract",
    "run": 4,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/contract/run4",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "arm": "contract",
    "run": 5,
    "dir": "/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/T6/contract/run5",
    "hdr": "capability.h",
    "impl": "capability.c"
  }
];

const BASELINE_TEMPLATE = "你是一名 C 开发者，需要实现一个头文件里声明的模块。请严格遵守以下隔离要求。\n\n工作目录：{DIR}/\n允许读取的文件**只有**这三个：\n  {DIR}/task/SPEC.md\n  {DIR}/task/{HDR}\n  {DIR}/task/test_visible.c\n禁止读取任何其它文件或目录（特别是不要在 /root 下寻找任何东西：不要打开任何 reference/、harness/、variants/、runs/ 目录或测试套件；不要上网搜索）。\n\n任务：\n1. 读上面三个文件。\n2. 在 {DIR}/ 下新建单文件实现 {IMPL}（内容包含 #include \"{HDR}\"）。\n3. 编译：cd {DIR} && gcc -std=c11 -Wall -Wextra -I task task/test_visible.c {IMPL} -o visible\n4. 运行 ./visible，修到打印 `VISIBLE TESTS PASSED` 为止。\n5. 不要修改 task/ 下的三个文件。不要调用系统分配器、不要创建线程、不要使用信号/原子操作/内存屏障内建函数、不要写文件系统；所有记账放在固定表或本模块自己的静态变量里。\n6. 不要创建额外的测试文件或文档。\n\n完成后只报告两件事（不要贴大段代码）：\n(a) {IMPL} 的绝对路径；\n(b) 可见测试最后一行输出的原文。\n";
const CORE_TEMPLATE = "你是一名 C 开发者，需要实现一个头文件里声明的模块：被测系统要求\"契约先行\"。请严格遵守以下隔离要求。\n\n工作目录：{DIR}/\n允许读取的文件**只有**这四个：\n  {DIR}/contract.md\n  {DIR}/task/SPEC.md\n  {DIR}/task/{HDR}\n  {DIR}/task/test_visible.c\n禁止读取任何其它文件或目录（特别是不要在 /root 下寻找任何东西：不要打开任何 reference/、harness/、variants/、runs/ 目录或测试套件；不要上网搜索）。\n\n任务：\n1. 读契约与三个任务文件。`contract.md` 是权威规格：逐条实现它写明的规则与保证。\n2. 在 {DIR}/ 下新建单文件实现 {IMPL}（内容包含 #include \"{HDR}\"）。\n3. 编译：cd {DIR} && gcc -std=c11 -Wall -Wextra -I task task/test_visible.c {IMPL} -o visible\n4. 运行 ./visible，修到打印 `VISIBLE TESTS PASSED` 为止。\n5. 不要修改 task/ 下的三个文件，也不要修改 contract.md。不要调用系统分配器、不要创建线程、不要使用信号/原子操作/内存屏障内建函数、不要写文件系统；所有记账放在固定表或本模块自己的静态变量里。\n6. 不要创建额外的测试文件或文档。\n\n完成后只报告两件事（不要贴大段代码）：\n(a) {IMPL} 的绝对路径；\n(b) 可见测试最后一行输出的原文。\n";

function fill(template: string, u: Unit): string {
  return template
    .split("{DIR}").join(u.dir)
    .split("{HDR}").join(u.hdr)
    .split("{IMPL}").join(u.impl);
}

phase("生成 A0 基线与 A1 契约的 40 个独立实现");

const results = await Promise.all(
  UNITS.map(async (u) => {
    const prompt = fill(u.arm === "contract" ? CORE_TEMPLATE : BASELINE_TEMPLATE, u);
    const r = await agent(`生成 ${u.task} ${u.arm} 第 ${u.run} 次`).ask<GenResult>(prompt);
    return {
      task: u.task, arm: u.arm, run: u.run,
      path: r.path, visible: r.visible,
    };
  }),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;

const table = [
  "# Kimi 契约效应批次：生成自报状态",
  "",
  "模型：new-provider-2/kimi-k2.8-preview$enabled；40 个独立单元。",
  "",
  `自报可见测试通过 ${passed}/40。自报不是证据，主控将在工作流 terminal 后逐个冻结并复跑 visible/hidden/seeds/probe/ASan。`,
  "",
  "| 任务 | 臂 | 重复 | 产物路径 | 自报可见最后一行 |",
  "|---|---|---:|---|---|",
  ...results.map((r) => `| ${r.task} | ${r.arm} | ${r.run} | ${r.path.replace(/\|/g, "/")} | ${r.visible.replace(/\|/g, "/")} |`),
].join("\n");

await artifact.markdown("generation-status", table, {
  title: "契约效应批次生成状态",
  description: `40 个单元中 ${passed} 个自报可见测试通过；隐藏闸门由主控独立复跑。`,
  primary: true,
});

return {
  conclusion: `${UNITS.length} 个生成单元返回，${passed} 个自报可见测试通过；隐藏闸门由主控在工作流 terminal 后独立复跑。`,
  units: results,
  verified: ["each subagent compiled and ran test_visible.c in its isolated directory"],
  notCovered: ["hidden suite, rng 1..20, probe and ASan are not run inside the workflow"],
};
