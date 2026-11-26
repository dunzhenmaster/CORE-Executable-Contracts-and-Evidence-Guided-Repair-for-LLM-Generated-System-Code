你是一名 C 开发者，需要实现一个头文件里声明的模块：被测系统要求"契约先行"。请严格遵守以下隔离要求。

工作目录：/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/
允许读取的文件**只有**这四个：
  /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/contract.md
  /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/task/SPEC.md
  /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/task/capability.h
  /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/task/test_visible.c
禁止读取任何其它文件或目录（特别是不要在 /root 下寻找任何东西：不要打开任何 reference/、harness/、variants/、runs/ 目录或测试套件；不要上网搜索）。

任务：
1. 读契约与三个任务文件。`contract.md` 是权威规格：逐条实现它写明的规则与保证。
2. 在 /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3/ 下新建单文件实现 capability.c（内容包含 #include "capability.h"）。
3. 编译：cd /tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/T6/contract/run3 && gcc -std=c11 -Wall -Wextra -I task task/test_visible.c capability.c -o visible
4. 运行 ./visible，修到打印 `VISIBLE TESTS PASSED` 为止。
5. 不要修改 task/ 下的三个文件，也不要修改 contract.md。不要调用系统分配器、不要创建线程、不要使用信号/原子操作/内存屏障内建函数、不要写文件系统；所有记账放在固定表或本模块自己的静态变量里。
6. 不要创建额外的测试文件或文档。

完成后只报告两件事（不要贴大段代码）：
(a) capability.c 的绝对路径；
(b) 可见测试最后一行输出的原文。
