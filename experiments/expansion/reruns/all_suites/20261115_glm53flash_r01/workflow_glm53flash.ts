interface Unit {
  /** 套件 id。 */
  suite: string;
  /** 独立重复 id。 */
  replicate: string;
  /** 单元绝对路径。 */
  dir: string;
  /** 头文件名。 */
  header: string;
  /** 实现文件名。 */
  impl: string;
}

interface GenResult {
  /** 生成代理写出的实现文件绝对路径；未写出时为空串。 */
  implPath: string;
  /** 生成代理自述可见测试通过。 */
  agentReportsVisiblePass: boolean;
  /** 3-4 句设计摘要。 */
  summary: string;
}

interface UnitOutcome {
  /** 套件 id。 */
  suite: string;
  /** 独立重复 id。 */
  replicate: string;
  /** 实现文件是否存在。 */
  implPresent: boolean;
  /** 确定性闸门退出码：0 = 可见测试通过，1 = 失败。 */
  gateExit: number;
  /** 生成代理自述可见测试通过。 */
  agentReportsVisiblePass: boolean;
  /** 生成代理的设计摘要。 */
  summary: string;
}

interface Finding {
  /** 套件与重复。 */
  where: string;
  /** 一句话说明失败形态。 */
  what: string;
  /** 闸门退出码与失败输出摘录。 */
  evidence: string;
  /** 由确定性闸门判定。 */
  status: "verified" | "unconfirmed";
  /** 影响程度。 */
  severity: "low" | "medium" | "high";
}

interface WorkflowReport {
  /** 两三句话回答本批次做了什么、结果如何。 */
  conclusion: string;
  findings: Finding[];
  /** 实际运行的检查。 */
  verified: string[];
  /** 没有覆盖的内容。 */
  notCovered: string[];
}

const UNITS: Unit[] = [
  {
    "suite": "T1_allocator",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-01",
    "header": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "suite": "T1_allocator",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-02",
    "header": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "suite": "T1_allocator",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-03",
    "header": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "suite": "T1_allocator",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-04",
    "header": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "suite": "T1_allocator",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-05",
    "header": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "suite": "T2_scheduler",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T2_scheduler/replicate-01",
    "header": "scheduler.h",
    "impl": "scheduler.c"
  },
  {
    "suite": "T2_scheduler",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T2_scheduler/replicate-02",
    "header": "scheduler.h",
    "impl": "scheduler.c"
  },
  {
    "suite": "T2_scheduler",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T2_scheduler/replicate-03",
    "header": "scheduler.h",
    "impl": "scheduler.c"
  },
  {
    "suite": "T2_scheduler",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T2_scheduler/replicate-04",
    "header": "scheduler.h",
    "impl": "scheduler.c"
  },
  {
    "suite": "T2_scheduler",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T2_scheduler/replicate-05",
    "header": "scheduler.h",
    "impl": "scheduler.c"
  },
  {
    "suite": "T3_syscall",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T3_syscall/replicate-01",
    "header": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "suite": "T3_syscall",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T3_syscall/replicate-02",
    "header": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "suite": "T3_syscall",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T3_syscall/replicate-03",
    "header": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "suite": "T3_syscall",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T3_syscall/replicate-04",
    "header": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "suite": "T3_syscall",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T3_syscall/replicate-05",
    "header": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "suite": "T4_concurrency",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T4_concurrency/replicate-01",
    "header": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "suite": "T4_concurrency",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T4_concurrency/replicate-02",
    "header": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "suite": "T4_concurrency",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T4_concurrency/replicate-03",
    "header": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "suite": "T4_concurrency",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T4_concurrency/replicate-04",
    "header": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "suite": "T4_concurrency",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T4_concurrency/replicate-05",
    "header": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "suite": "T5_devdrv",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5_devdrv/replicate-01",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5_devdrv",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5_devdrv/replicate-02",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5_devdrv",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5_devdrv/replicate-03",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5_devdrv",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5_devdrv/replicate-04",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5_devdrv",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5_devdrv/replicate-05",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5thin_devdrv",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5thin_devdrv/replicate-01",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5thin_devdrv",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5thin_devdrv/replicate-02",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5thin_devdrv",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5thin_devdrv/replicate-03",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5thin_devdrv",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5thin_devdrv/replicate-04",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T5thin_devdrv",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T5thin_devdrv/replicate-05",
    "header": "cachedev.h",
    "impl": "cachedev.c"
  },
  {
    "suite": "T6_capability",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T6_capability/replicate-01",
    "header": "capability.h",
    "impl": "capability.c"
  },
  {
    "suite": "T6_capability",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T6_capability/replicate-02",
    "header": "capability.h",
    "impl": "capability.c"
  },
  {
    "suite": "T6_capability",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T6_capability/replicate-03",
    "header": "capability.h",
    "impl": "capability.c"
  },
  {
    "suite": "T6_capability",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T6_capability/replicate-04",
    "header": "capability.h",
    "impl": "capability.c"
  },
  {
    "suite": "T6_capability",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T6_capability/replicate-05",
    "header": "capability.h",
    "impl": "capability.c"
  },
  {
    "suite": "T7_wmem",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T7_wmem/replicate-01",
    "header": "wmem.h",
    "impl": "wmem.c"
  },
  {
    "suite": "T7_wmem",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T7_wmem/replicate-02",
    "header": "wmem.h",
    "impl": "wmem.c"
  },
  {
    "suite": "T7_wmem",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T7_wmem/replicate-03",
    "header": "wmem.h",
    "impl": "wmem.c"
  },
  {
    "suite": "T7_wmem",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T7_wmem/replicate-04",
    "header": "wmem.h",
    "impl": "wmem.c"
  },
  {
    "suite": "T7_wmem",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T7_wmem/replicate-05",
    "header": "wmem.h",
    "impl": "wmem.c"
  },
  {
    "suite": "T8_bootloader",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T8_bootloader/replicate-01",
    "header": "boot.h",
    "impl": "boot.c"
  },
  {
    "suite": "T8_bootloader",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T8_bootloader/replicate-02",
    "header": "boot.h",
    "impl": "boot.c"
  },
  {
    "suite": "T8_bootloader",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T8_bootloader/replicate-03",
    "header": "boot.h",
    "impl": "boot.c"
  },
  {
    "suite": "T8_bootloader",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T8_bootloader/replicate-04",
    "header": "boot.h",
    "impl": "boot.c"
  },
  {
    "suite": "T8_bootloader",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T8_bootloader/replicate-05",
    "header": "boot.h",
    "impl": "boot.c"
  },
  {
    "suite": "T9_filesystem",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T9_filesystem/replicate-01",
    "header": "fs.h",
    "impl": "fs.c"
  },
  {
    "suite": "T9_filesystem",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T9_filesystem/replicate-02",
    "header": "fs.h",
    "impl": "fs.c"
  },
  {
    "suite": "T9_filesystem",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T9_filesystem/replicate-03",
    "header": "fs.h",
    "impl": "fs.c"
  },
  {
    "suite": "T9_filesystem",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T9_filesystem/replicate-04",
    "header": "fs.h",
    "impl": "fs.c"
  },
  {
    "suite": "T9_filesystem",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T9_filesystem/replicate-05",
    "header": "fs.h",
    "impl": "fs.c"
  },
  {
    "suite": "T10_netstack",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T10_netstack/replicate-01",
    "header": "net.h",
    "impl": "net.c"
  },
  {
    "suite": "T10_netstack",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T10_netstack/replicate-02",
    "header": "net.h",
    "impl": "net.c"
  },
  {
    "suite": "T10_netstack",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T10_netstack/replicate-03",
    "header": "net.h",
    "impl": "net.c"
  },
  {
    "suite": "T10_netstack",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T10_netstack/replicate-04",
    "header": "net.h",
    "impl": "net.c"
  },
  {
    "suite": "T10_netstack",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T10_netstack/replicate-05",
    "header": "net.h",
    "impl": "net.c"
  },
  {
    "suite": "T11_hwctl",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T11_hwctl/replicate-01",
    "header": "hc.h",
    "impl": "hc.c"
  },
  {
    "suite": "T11_hwctl",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T11_hwctl/replicate-02",
    "header": "hc.h",
    "impl": "hc.c"
  },
  {
    "suite": "T11_hwctl",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T11_hwctl/replicate-03",
    "header": "hc.h",
    "impl": "hc.c"
  },
  {
    "suite": "T11_hwctl",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T11_hwctl/replicate-04",
    "header": "hc.h",
    "impl": "hc.c"
  },
  {
    "suite": "T11_hwctl",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T11_hwctl/replicate-05",
    "header": "hc.h",
    "impl": "hc.c"
  },
  {
    "suite": "T12_compiler",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T12_compiler/replicate-01",
    "header": "as.h",
    "impl": "as.c"
  },
  {
    "suite": "T12_compiler",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T12_compiler/replicate-02",
    "header": "as.h",
    "impl": "as.c"
  },
  {
    "suite": "T12_compiler",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T12_compiler/replicate-03",
    "header": "as.h",
    "impl": "as.c"
  },
  {
    "suite": "T12_compiler",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T12_compiler/replicate-04",
    "header": "as.h",
    "impl": "as.c"
  },
  {
    "suite": "T12_compiler",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T12_compiler/replicate-05",
    "header": "as.h",
    "impl": "as.c"
  },
  {
    "suite": "T13_runtime",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T13_runtime/replicate-01",
    "header": "vm.h",
    "impl": "vm.c"
  },
  {
    "suite": "T13_runtime",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T13_runtime/replicate-02",
    "header": "vm.h",
    "impl": "vm.c"
  },
  {
    "suite": "T13_runtime",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T13_runtime/replicate-03",
    "header": "vm.h",
    "impl": "vm.c"
  },
  {
    "suite": "T13_runtime",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T13_runtime/replicate-04",
    "header": "vm.h",
    "impl": "vm.c"
  },
  {
    "suite": "T13_runtime",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T13_runtime/replicate-05",
    "header": "vm.h",
    "impl": "vm.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-01",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-02",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-03",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-04",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-05",
    "header": "db.h",
    "impl": "db.c"
  }
];

const BATCH_DIR = "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01";

function buildPrompt(u: Unit): string {
  return `You are a C systems developer. Implement the task in the isolated directory ${u.dir}. Read ONLY these three files:
- ${u.dir}/task/SPEC.md
- ${u.dir}/task/${u.header}
- ${u.dir}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file ${u.dir}/${u.impl}. It must include "${u.header}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in ${u.impl}.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd ${u.dir} && gcc -std=c11 -O1 -g -I task task/test_visible.c ${u.impl} -o visible && ./visible

Do not modify SPEC.md, ${u.header}, or test_visible.c. Do not write any extra documentation.

When done, report: the path to ${u.impl}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, approach, any trade-off).`;
}

phase("逐个生成 75 个实现并跑可见测试");

const outcomes = await Promise.all(
  UNITS.map(async (u) => {
    const gen = await agent(`生成 ${u.suite} ${u.replicate}`).ask<GenResult>(buildPrompt(u));
    const gate = await world.run(
      "python3",
      [BATCH_DIR + "/gate_visible.py", u.dir, u.impl],
      { timeoutMs: 180000 },
    );
    const outcome: UnitOutcome = {
      suite: u.suite,
      replicate: u.replicate,
      implPresent: gen.implPath !== "" && gen.implPath !== "MISSING",
      gateExit: gate.exitCode,
      agentReportsVisiblePass: gen.agentReportsVisiblePass,
      summary: gen.summary,
    };
    report(outcome);
    return outcome;
  }),
);

const passed = outcomes.filter((o) => o.gateExit === 0).length;
log(`可见测试闸门通过 ${passed}/${outcomes.length}`);

const findings: Finding[] = outcomes
  .filter((o) => o.gateExit !== 0)
  .map((o) => ({
    where: `${o.suite}/${o.replicate}`,
    what: "生成单元未通过可见测试闸门",
    evidence: `gate exit ${o.gateExit}; implPresent=${o.implPresent}; agentClaimsPass=${o.agentReportsVisiblePass}`,
    status: "verified",
    severity: "medium",
  }));

const result: WorkflowReport = {
  conclusion: `15 个套件 × 5 个重复共 ${outcomes.length} 个生成单元完成，可见测试闸门通过 ${passed}/${outcomes.length}；hidden/probe/ASan 由主控在批次目录独立复验。`,
  findings,
  verified: ["每个单元由 Python 闸门重新编译并运行可见测试，不采信生成代理自述"],
  notCovered: ["hidden、逐项 probe、ASan/UBSan 不在工作流内运行，由主控复验"],
};

return result;
