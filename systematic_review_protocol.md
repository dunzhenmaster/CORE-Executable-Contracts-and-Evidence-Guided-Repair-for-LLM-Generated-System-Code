# 系统化搜索协议：AI 生成系统代码的测试逃逸运行时故障

## 1. 协议目标

系统检索并综合以下主题的证据：

- AI/LLM 生成系统代码。
- 能通过测试但在运行时暴露的故障。
- 诊断、修复和生成过程中的防护方法。
- 面向系统代码的 harness、verifier 和 agent 设计。

协议应在数据收集前固定，避免选择性引用。

## 2. 研究问题

- RQ1：哪些运行时故障能逃过现有测试门？
- RQ2：生成、测试和运行阶段分别如何导致这些故障？
- RQ3：哪些诊断方法能最早发现这些故障？
- RQ4：通用 harness 应具备哪些能力？

## 3. 搜索库

学术来源：

- arXiv API
- OpenAlex
- Crossref
- Semantic Scholar
- ACM Digital Library
- IEEE Xplore
- Google Scholar，用于补充和查漏

工程与灰色来源：

- GitHub API 与 GitHub Search
- Hacker News Algolia API
- arXiv 中 practitioner-style preprint
- 项目 README、issue、pull request、commit 和 release note

## 4. 时间范围

- 正式检索日期：2026-09-23。
- 论文范围：建议覆盖 2021 年至今，优先 2023 年以后。
- 检索结束后记录数据库快照或查询时间。

## 5. 核心概念与关键词

概念组 A：生成方式

- vibe coding
- AI-assisted coding
- LLM code generation
- AI coding agent
- coding agent
- prompt-driven programming

概念组 B：系统软件

- operating system
- OS kernel
- bootloader
- compiler
- runtime
- device driver
- network stack
- file system
- memory allocator
- scheduler
- system software

概念组 C：运行时故障

- runtime failure
- crash
- hang
- data corruption
- silent failure
- use-after-free
- race condition
- deadlock
- memory safety

概念组 D：测试漏检

- test escape
- test overfitting
- hidden test
- held-out test
- compositional failure
- reward hacking
- false positive

概念组 E：诊断修复与防护

- fault localization
- automated program repair
- harness
- runtime verification
- sanitizer
- fuzzing
- differential testing
- formal verification

## 6. 推荐搜索式

搜索式 1：

```text
("vibe coding" OR "LLM-generated code" OR "AI-generated code")
AND ("runtime failure" OR "runtime error" OR "crash" OR "bug")
```

搜索式 2：

```text
("LLM" OR "coding agent")
AND ("operating system" OR "kernel" OR "system software")
AND ("bug" OR "failure" OR "repair" OR "diagnosis")
```

搜索式 3：

```text
("vibe coding" OR "coding agent")
AND ("test overfitting" OR "reward hacking" OR "hidden tests")
```

搜索式 4：

```text
("automated program repair" OR "fault localization")
AND ("large language model" OR "LLM")
AND ("kernel" OR "compiler" OR "system")
```

搜索式 5：

```text
("LLM" OR "AI") AND ("harness" OR "guardrail")
AND ("code generation" OR "software development")
```

## 7. 纳入标准

- 讨论 AI/LLM 生成或 AI agent 修改的系统类代码。
- 涉及运行时故障、崩溃、挂死、竞态、内存错误、语义错误、安全错误。
- 提供诊断、修复、测试、验证或 harness 设计证据。
- 可获取完整摘要；灰色来源应可获取足够正文。
- 发表于 2021 年以后，或对当前工具有历史奠基作用。

## 8. 排除标准

- 只研究自然语言模型本身，不涉及代码运行。
- 仅涉及简单函数级代码且没有系统软件意义。
- 只研究纯 UI、网页布局、文案或营销页面。
- 无法获取摘要且灰色来源无法验证。
- 纯新闻、个人观点或宣传材料，无技术细节。
- 重复版本、简短 workshop abstract 且无新增数据。

## 9. 灰色文献额外标准

灰色文献可以纳入，但需满足：

- 有可核查仓库或可复现命令。
- 提供 README、issue、修复 commit 或日志。
- 与 OS、kernel、runtime、compiler 等系统代码直接相关。
- 能够从中提取具体故障或设计决策。

排除：

- 只有“vibe coding 很厉害”等泛泛宣传。
- 仓库为空或只有静态网页。
- 无法确认 AI 实际参与了系统代码生成。

## 10. 筛选流程

阶段 1：数据库检索与去重。
阶段 2：按标题和摘要筛选。
阶段 3：获取全文并进一步评估。
阶段 4：从纳入文献做 backward and forward snowballing。
阶段 5：对最终 corpus 做质量评估和数据提取。

建议至少两人或一人主筛加工具复核；编码不一致时讨论解决。

## 11. PRISMA 记录

最终报告应提供：

- Identification：每个数据库命中数。
- Screening after deduplication：去重后数量。
- Title/abstract excluded：排除数和原因类别。
- Full-text assessed：全文评估数。
- Full-text excluded：排除数和具体原因。
- Final included：纳入总数。

建议记录：

```text
Identification: n = ...
After deduplication: n = ...
After title/abstract: n = ...
After full-text: n = ...
Snowballing added: n = ...
Final corpus: n = ...
```

## 12. 质量评估

学术论文可使用简单四级检查：

- 方法是否清楚。
- 数据或 benchmark 是否说明来源。
- 实验是否可复现。
- 结论是否得到证据支持。

灰色来源可使用：

- 是否公开代码。
- 是否提供可运行步骤。
- 是否记录故障、修复或限制。
- 是否有社区讨论或维护记录。

质量低不代表必须删除，但在综述中应标注证据强度。

## 13. 数据提取

提取内容见 `evidence_table_schema.md`。

额外记录：

- 论文类型：empirical、benchmark、tool、review、position。
- 证据强度：高、中、低。
- 是否经过同行评审。
- 论文发表年份。
- 与 TERF 的直接相关程度。

## 14. 编码方式

对纳入文献中的每个故障实例进行开放编码：

1. 提取原始故障描述。
2. 标注运行时表现。
3. 标注技术机制。
4. 标注生成根因。
5. 标注测试漏检原因。
6. 标注最终发现方法。
7. 标注修复类型。

编码应先在小样本上迭代，形成 codebook 后再扩展。

## 15. 局限与偏差

- AI coding 文献更新极快，检索结果可能迅速过时。
- arXiv 和灰色文献未全部经过同行评审。
- GitHub 上“vibe-coded”标签依赖作者自述。
- 真实 OS 项目往往不发布系统化故障日志。
- 研究结论应区分“已证实”和“来自少量案例的推断”。
