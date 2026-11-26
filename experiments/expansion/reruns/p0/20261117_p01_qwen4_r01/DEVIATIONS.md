# DEVIATIONS — 20261117_p01_qwen4_r01

## D1（设计变量）修复模型 DeepSeek-Flash → Qwen4-Max
本批的实验变量，见 PREREG §1。

## D2 派发机制：CreateWorkflow 子代理 → create_chat_session 独立会话
host 拒绝显式 `model=qmodel_latest`（原 qwen4 生成批次已记录
`CHAT_SESSION_MODEL_SELECTION_REJECTED`）。改为会话模型继承 +
逐单元 host 侧 runtime-config 取证（`logs/model_identity/`）。

## D3 隔离档位：workflow 隔离目录 → 弱隔离（同机 root，仅提示词约束）
与 mm/qwen4 生成批次同档；事后泄漏抽查（`leakage_check.py`）。

## D4（控制器搭建错误，已纠正）attempt-01 起始文件误用原批修复后产物
- **发现**：2026-11-17，`v4pro--syscall--r1/rc` 会话报告其工作区 syscall.c
  SHA（c5ba641b…）与 EVIDENCE 快照（9de5f892…）不一致。
- **根因**：原批 `20261115_p01/workspaces/<unit>/<arm>/<impl>` 保存的是
  **DeepSeek 修复后**的实现（原批 verify 从该处读修复产物）；setup_batch.py
  逐字节复制原工作区时把修复后产物当成了起始失败产物。正确的起始文件是
  `verification/<unit>/baseline/<impl>`（units.tsv 冻结哈希）。
- **影响范围**：前 5 个派发单元（v4pro--syscall--r1 r0/rc、r2 r0/rc、r3 r0）。
  其中 3 个已完成（r1/r0、r1/rc、r2/r0），2 个运行中被 stop（r2/rc、r3/r0）。
  其余 59 个单元尚未派发，未受影响。
- **纠正**：
  1. 停止 2 个运行中会话（e3aac088、3a00e931）；
  2. 全部 64 个工作区的实现文件用冻结 baseline 覆盖，逐一 SHA-256 校验
     与 units.tsv 一致（64/64 通过）；清理被停会话遗留 scratch 文件；
  3. EVIDENCE.md、contract.md、task/ 三件套不受影响（修复过程不改它们，
     复制时已逐文件哈希核对）；
  4. 5 个受影响单元标记 attempt-02 重新派发（全新会话）；attempt-01 的
     会话转录与报告保留存档（报告文件加 `.invalid-attempt1` 后缀），
     不计入任何结局统计；
  5. MANIFEST.json 逐单元更新 workspace 实现哈希并加 `impl_reset_from` 注记。
- **性质**：控制器搭建错误，不是模型能力失败；不计入 missing/修复失败。
  配对设计本身不变：两臂仍从同一冻结 baseline 出发。
- **教训**：复用历史批次工作区时，必须区分"起始输入"与"实验后状态"；
  起始文件一律以冻结哈希（units.tsv）为准，而不是目录位置。