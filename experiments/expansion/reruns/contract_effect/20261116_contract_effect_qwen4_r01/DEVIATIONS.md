# 偏差与说明 — 20261116_contract_effect_qwen4_r01（Qwen4-Max）

记录执行中相对协议模板的偏差/适配，及其对有效性的影响。无契约、头文件、可见测试或隐藏/probe 源码被修改。

## D1. 模型选择被宿主拒绝 → 会话继承 + 宿主侧身份证明（设计适配，已预注册）
- 现象：`create_chat_session` 显式传 `model=qmodel_latest` 被宿主拒绝（CHAT_SESSION_MODEL_SELECTION_REJECTED: unsupported）。
- 处理：不传 model 参数，会话继承控制器模型；身份证据改用宿主侧 transcript 的 `runtime-config` 记录（`model=qmodel_latest`）。`record_dispatch.py` 对每个会话校验 model，若 ≠ qmodel_latest 立即 STOP。
- 影响：46/46 会话（40 生成 + 6 修复）均验证为 qmodel_latest；证据存 `logs/model_identity/` 与 `dispatch_log.jsonl`。比自报更强。reasoningEffort=null → 目录默认 high（记 high-default）。

## D2. T1/contract/run5 默认 hidden 无 `[FAIL]` 行
- 现象：该单元默认 hidden 在打印任何 `[FAIL]` 前即失败（hidden=FAIL，failure_names 为空），但 seeds 1..20 给出明确检查名。
- 处理：EVIDENCE.md 的"Hidden assertion failures"标注"(no [FAIL] line captured; see seed scan / sanitizer below)"，并以种子扫描的 behavior-level 检查名（alignment: aligned_alloc misaligned pointer；aligned_lifecycle: live block content corrupted / overlapping usable ranges）作为观测证据。
- 影响：符合协议"隐藏为首错返回时须用逐项 probe/seed 结果"的要求；未泄漏任何隐藏源码。该单元 A2 修复后全闸门 PASS。

## D3. 记录/核对脚本为支持 A2 做的最小扩展（工具变更，非数据）
- `record_dispatch.py`：新增可选第 5 参数（dispatch.json 目标目录），使修复单元的 dispatch.json 落在 `repair/qwen4-max/<task>/runN/`（冻结时一并复制）。身份校验逻辑不变。
- `check_prompts.py`：对 `contract+repair` 单元从修复目录读取 PROMPT.md 进行逐字比对。
- 影响：仅记录/核对路径，不影响闸门判定。最终 46/46 prompt 逐字一致。

## D4. 修复会话的临时复现探针
- 现象：修复提示规则 4 要求"不要创建额外的测试文件或文档"。部分修复会话用 `/tmp` 或 stdin 管道编译临时复现/压力探针。
- 核查：6 个修复提交目录最终仅含允许文件（impl、contract.md、task/三件、EVIDENCE.md、PROMPT.md、dispatch.json）及 `visible` 构建二进制；无额外 .c 测试文件残留，无隐藏/probe 源码被拷入。
- 影响：提交目录合规；冻结只复制 impl 与允许文件，临时探针不进入闸门。闸门由控制器用套件隐藏测试独立编译运行，与被测模型自测无关。

## D5. T1 无 probe（套件设计）
- T1（allocator）套件无 `probe_edges.c`，probe 记 n/a；以 hidden + seeds + ASan 为闸门。与协议一致，非偏差。

## D6. 自报与闸门不一致（以闸门为准）
- T1/contract+repair/run1：修复者自报根因已修、自测压力通过，但独立隐藏闸门仍判 `realloc_semantics: realloc(NULL, n) failed`（ seeds 0/20）。最终记 FAIL。
- 影响：体现"不信任被测模型自报"的必要性；该单元为本批唯一未修复单元。

## 合规确认
- 未修改任何 contract.md / 头文件 / test_visible.c / 隐藏或 probe 源码。
- 生成/修复实现文件未引用隐藏测试、harness/、reference/、runs/、/root/ 路径；工作会话 transcript 无禁区工具调用（泄漏抽查干净）。
- 未使用系统分配器/线程/信号/原子/内存屏障内建/文件系统写（实现均为固定表+静态记账；抽查未见违禁 API）。
- 仅写入本批次目录与 /tmp 生成目录；未改动既有 results/runs/cases.csv/论文。