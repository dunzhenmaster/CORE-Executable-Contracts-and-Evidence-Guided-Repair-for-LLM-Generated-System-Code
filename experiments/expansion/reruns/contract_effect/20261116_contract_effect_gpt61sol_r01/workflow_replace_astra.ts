interface GenResult {
  /** Absolute path of the implementation the agent wrote. */
  path: string;
  /** The last line printed by the visible test. */
  visible: string;
}

interface Unit {
  /** Task name (allocator/syscall). */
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
    "task": "allocator",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261117_gpt61sol_replace_astra/allocator/baseline/run1",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "allocator",
    "arm": "contract",
    "run": 1,
    "dir": "/tmp/20261117_gpt61sol_replace_astra/allocator/contract/run1",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "syscall",
    "arm": "baseline",
    "run": 1,
    "dir": "/tmp/20261117_gpt61sol_replace_astra/syscall/baseline/run1",
    "hdr": "syscall.h",
    "impl": "syscall.c"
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

phase("用 gpt-6.1-sol 重新生成 3 个替换 astra 的实现");

const results = await Promise.all(
  UNITS.map(async (u) => {
    const prompt = fill(u.arm === "contract" ? CORE_TEMPLATE : BASELINE_TEMPLATE, u);
    const r = await agent(`gen-${u.task}-${u.arm}-run${u.run}`).ask<GenResult>(prompt);
    return {
      task: u.task, arm: u.arm, run: u.run,
      path: r.path, visible: r.visible,
    };
  }),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;
return {
  conclusion: `${UNITS.length} 个替换单元返回，${passed} 个自报可见测试通过；隐藏闸门由主控在工作流 terminal 后独立复跑，不采信自报。`,
  findings: results.map((r) => ({
    where: r.path,
    what: `${r.task} ${r.arm} run${r.run} 自报可见末行：${r.visible}`,
    evidence: r.visible,
    status: "unconfirmed" as const,
    severity: "medium" as const,
  })),
  verified: ["每个子代理在各自隔离目录内编译并运行 test_visible.c（仅可见测试）"],
  notCovered: ["hidden 套件、rng 1..20、probe、ASan 按隔离协议不在 workflow 内运行，由主控独立复跑"],
};
