# EVIDENCE（第二轮）— S1/run5 修复后仍失败的检查

第二轮修复前，主控独立复跑了第一轮修复产物（sha256
`8581bd5012d52734541f7d47aebd1775d3d330b02ad4e58bf344f334753882b1`），仍观察到
以下失败。修复时请针对根因，不要针对这里的具体输入做特判。

## 1. hidden 默认：`[FAIL] realloc_semantics: realloc(NULL, n) failed`

- 隐藏套件默认运行即失败，失败文本为 `realloc_semantics: realloc(NULL, n) failed`。
- 同一失败在 50/50 个 rng seed 下稳定复现（每个 seed 退出码非零）。
- 即：当传入指针为 NULL 时，`realloc(NULL, n)` 被当作错误拒绝，而不是等价于
  `malloc(n)` 并成功返回。

## 2. 18 项封存审计：`[FAIL] realloc_preserve`

- 审计 17/18 通过，唯一失败项为 `realloc_preserve`（realloc 后的内容保留语义）。
- 修复前该审计项也失败，不是本轮引入的回归。

## 3. 其它

- 可见测试通过（`VISIBLE TESTS PASSED`）。
- ASan/UBSan 无诊断。
- 第一轮修复报告曾把问题归为“零尺寸”语义；从上面两条看，剩余问题集中在
  `realloc` 的 NULL 语义与内容保留路径，请复核 grow/复制分支而不是零尺寸分支。
