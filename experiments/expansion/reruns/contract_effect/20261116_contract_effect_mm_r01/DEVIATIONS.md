# DEVIATIONS — 20261116_contract_effect_mm_r01

偏离记录格式：发生时间、偏离内容、原因、是否影响测量口径。

## D1（2026-11-16，生成阶段）并发度 WORKERS 3 → 5

- **偏离**：PREREG 预登记 `WORKERS = 3`；执行中提升到 5。
- **原因**：T1 契约臂（A1）单单元耗时 8–15 分钟（模型在可见测试通过后自行做了大量随机压测与调试），
  3 并发下 40 个单元预计需要 1.5–2 小时。提升并发只压缩墙钟时间。
- **是否影响口径**：**不影响**。每个单元是独立上下文、独立目录、互不共享状态；
  并发度不影响被测模型的行为或闸门判定；PREREG 固定的 REPS=5、臂、任务、契约、提示词、闸门定义全部未变。
- **处置**：已在此处记录；若出现同源 provider 限流导致的单元失败，按"最多重试一次 attempt-02，仍失败记 missing"处理，
  并在报告中单列 missing 数。

## D2（2026-11-16，预检）模型身份：显式 model 选择被拒，改为会话模型继承

- **偏离**：用户要求"指定用哪个模型开子agent"，原计划在 `create_chat_session` 上传 `model=mmodel` 显式指定。
- **实测**：host 侧返回 `CHAT_SESSION_MODEL_SELECTION_REJECTED: unsupported`（本远端目标不支持应用目录里的 modelKey 选择）；
  对本机/对端 device 的 `chat.sessions/getModels` 查询分别返回 `APPLICATION_INTERNAL` / `WORKSPACE_NOT_FOUND`，
  只有本地 peer workspace 能读到目录。
- **处置**：不传 `model` 参数，会话继承本会话模型。预检烟测中子会话自报模型为 `MiniMax-M3.1-Flash`，
  与目标模型一致，且不依赖代理自述之外的隐式替换（会话模型本身即为 `MiniMax-M3.1-Flash`）。
- **是否影响口径**：模型身份 = `MiniMax-M3.1-Flash`（app modelKey `mmodel`），与用户选择一致；不影响实验设计。

## D3（2026-11-16，生成阶段）生成目录内的 `visible` 二进制残留

- **偏离**：被测模型在单元目录里留下了自建的 `visible` 编译产物（协议 §8 要求生成目录不得有测试二进制残留）。
- **处置**：冻结到 `units/` 时只复制 `task/` 三件套、契约、产物源码、`PROMPT.md`、`dispatch.json`，不复制 `visible`。
- **核查更正（2026-11-16，事后核查）**：冻结后的 `units/` 目录内**可执行文件数为 0**（`find units -type f -perm -u+x` 无输出），
  该要求已满足；但**生成目录 `/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/` 下 40 个单元目录
  仍各留有一个 `visible` 二进制**（模型自建，非冻结阶段删除——本条更正 D3 原文"生成目录内的 `visible` 在冻结阶段删除"的不准确表述）。
  这些二进制**全部由被测模型自行编译**（源码为 `task/test_visible.c`）；主控的 hidden/probe/ASan 二进制一律构建在
  `/tmp/ce_*` 下并在闸门结束后删除，**从未写入生成目录**。
- **是否影响口径**：不影响。闸门只从源码重新编译运行，不使用这些二进制；`units/` 内冻结产物无二进制残留；
  产物 sha256 与生成目录一致（如 T1/baseline/replicate-01 现场核对 `ad43ccbd54ce7f37…` = 冻结副本哈希）。
  生成目录中的 `visible` 予以保留而不追溯删除，以便事后审计可复查。

## D4（2026-11-16，A2 修复阶段）A2 队列与修复结果

- **A2 队列**：A1（contract 臂）全闸门失败且 visible 通过的单元共 4 个——T4/replicate-01、
  T4/replicate-03、T6/replicate-02（hidden 默认种子挂起）、T6/replicate-04。其余 16 个 A1 单元
  A1 已通过，按协议不进入修复（A2 行记为 `not_needed`，产物与 A1 同一 sha256）。
- **证据形态**：每个修复工作目录只含 `task/` 三件套 + `contract.md` + `EVIDENCE.md` + A1 产物 + `PROMPT.md`；
  `EVIDENCE.md` 只写行为层信息（失败检查名、观测值与期望值的对照、最小复现步骤），不含 hidden/probe 源码。
- **修复轮次**：单轮，同一模型，新上下文，`rq6/prompts/repair.md` 逐字使用，仅替换 {DIR}/{HDR}/{IMPL}。
- **结果**：4 个进入修复的单元中 3 个通过全部闸门（T4/r3、T6/r2、T6/r4），1 个仍未通过（T4/r1，
  残留失败检查 `randomized_invariants`）。
- **是否影响口径**：不影响 A0/A1 比较（配对分析 A1 vs A2 单独报告）。

## D5（2026-11-16，闸门阶段）闸门超时按协议取值，与 Kimi 兄弟批次不同

- **偏离**：本批次闸门超时按用户协议 §7 取值：visible/hidden 120s、每 seed 60s、probe/ASan 120s；
  兄弟批次 `20261115_contract_effect_kimi_r01` 的脚本用的是 visible/hidden 60s、每 seed 20s。
- **原因**：以用户协议为准；更宽的超时只会把"慢"判成"挂"的误判概率降低，不会把失败判成通过。
- **是否影响口径**：对本批次内部比较**不影响**；与 Kimi 批次的跨模型对照存在**轻微**口径差异，
  报告中已注明。

## D6（2026-11-16，生成阶段）一次基础设施失败与重试

- **事件**：`T4/baseline/replicate-01` 的 attempt-01 会话在读完三个任务文件后 turn 失败（`status: failed`，
  宿主监督回调确认该 turn 于 04:54:43Z 失败），单元目录内未产出任何文件；判定为基础设施失败，
  按缺失策略以 attempt-02 新上下文重试一次。
- **处置**：attempt-02 成功产出并通过冻结与闸门；该单元无 `missing`。
- **记录订正（2026-11-16，事后核查）**：首次冻结时，重试产物被写进标着 `attempt-01` 的目录，
  而闸门日志也落在 `verification/.../T4/baseline/replicate-01/attempt-01`，造成"目录名/日志名与实际 attempt 不符"。
  现已调整为：冻结产物、闸门日志、`results_generation.csv`/`results.csv`/`units.tsv` 的 attempt 字段统一为 `attempt-02`；
  `attempt-01` 目录保留 `ATTEMPT-01-FAILED.md` 与对应 `dispatch.json`（失败会话 `3c2b1702…`）作为审计痕迹；
  `verify_contract_effect.py` 增加 `ATTEMPTS` 覆盖表，使复跑该单元仍落在 `attempt-02`。
- **是否影响口径**：不影响。重试属于协议允许的至多一次重试，记录在 `dispatch_log.jsonl` 与 `state.tsv`。
  订正只改目录/字段命名与日志落点，产物 sha256、闸门判定与 `analysis.json` 前后完全一致（逐字节比对）。

## D7（2026-11-16，记录层补录）8 个 T3 单元的派发记录缺失，按宿主 transcript 复原

- **事件**：`T3/baseline/replicate-01..05` 与 `T3/contract/replicate-01..03` 在第一波派发时未写入
  `dispatch_log.jsonl`，其 `dispatch.json` 的 `session_id` 为空；`T1/contract/run2` 的末条状态停留在 `running`。
  这是**记录缺失**，不是执行缺失：8 个单元的产物、可见测试、闸门结果均已正常产生并被冻结判定。
- **处置**：宿主为每个委派会话在 `/root/.qoder-cn/projects/-root-vibe-coding--os------------───/<sessionId>.jsonl`
  保留独立 transcript，且 transcript 中含该单元的工作目录路径。据此用 `backfill_dispatch.py` **精确复原**
  单元↔会话映射（按目录路径匹配，不依赖时间戳猜测），为 8 个单元补写 `dispatched`/`completed` 两条记录，
  并为 `T1/contract/run2` 补写完成记录（时间取自宿主监督回调 04:45:48Z）。
  同时修正 `attach_dispatch_records.py`：`dispatched_at_utc` 原先错误地取末条记录时间，现改为该单元最早记录时间，
  并新增 `completed_at_utc`/`status` 字段；A2 单元的 `PROMPT.md`/`EVIDENCE.md` 现从 `repair/` 工作目录复制进冻结目录
  （此前只复制了 `dispatch.json`）。
  另订正：此前 A2 的 `EVIDENCE.md` 被误复制进同名编号的 baseline/contract 单元目录（如 `T4/baseline/replicate-01`），
  现限定只复制到 `contract+repair` 目录，并清除了 8 处误置副本。
- **核查结果**：44 个单元目录现均有 `session_id`、`dispatched_at_utc`、`completed_at_utc`、`PROMPT.md`、`dispatch.json`；
  **44 个单元对应 44 个互不相同的会话**（无复用），进一步支持"每单元一个全新上下文"。
  全部冻结产物 sha256 与 `results_*.csv` 记录一致，且与生成目录中的现文件一致（0 处不符）。
- **时间戳语义**：`dispatch_log.jsonl` 中由主控轮询写入的 `ts_utc` 是**主控观测到该状态的时刻**，
  不等于被测会话的实际结束时刻（例：`T1/contract/replicate-05` 记录为 04:53:48Z，宿主监督回调报告的实际完成时刻为 04:52:30Z）。
  两者在分钟量级内一致，不影响任何判定；补录单元的时间戳则直接取自会话 transcript 的首末活动时间戳。
- **是否影响口径**：**不影响**。本条只改记录与元数据，未触碰任何被测实现、契约、测试或闸门判定；
  所有结果数值（`results_generation.csv` / `results_repair.csv` / `analysis.*`）在补录前后完全相同。

