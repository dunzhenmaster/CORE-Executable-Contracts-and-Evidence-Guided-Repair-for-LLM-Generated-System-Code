# 复跑观察笔记（滚动）

> 逐面板记录主控复验后的故障形态；最终报告从本文件与 `results.csv` 生成。

## t1_allocator（4/5 escaped，1 clean）
- 4/5 的 hidden 首错是 `edge_cases: malloc(0) should return NULL`；run3 另有 `alignment: overlapping usable ranges` 与 `aligned_lifecycle: live block content corrupted`。
- run5 是干净产物（可见 + hidden + 20 seed + ASan 全过）。
- 与原始 DeepSeek 对比：原批 5/5 逃逸（P003–P013），`malloc(0)` 是复发型合同边缘；doubao 的分布几乎相同，只多一个干净产物。

## t2_scheduler（5/5 escaped）
- 5/5 同型：`sched_run(1)` 在最后一个任务退出后 / 没有可运行任务时 / 没有任务时都不提前停止；探针 `run_stops_when_nothing_live`、`run_zero_ticks_with_no_tasks` 5/5 失败。
- 5/5 另有 `slot_reuse_after_exit`；run2/3 还有非法优先级被夹取。
- 与原始 DeepSeek 对比：原批 5/5 逃逸，主因槽位不复用（5/5）+ 非法优先级（4/5），`sched_run` 提前停止只有 run5 一条。doubao 把**运行停止规则**变成了共同主因。

## t3_syscall（5/5 escaped）
- 5/5 同型：`SYS_LIMIT` 允许把容量缩到已暂存字节以下（hidden `privilege` + `randomized_invariants`；探针 `limit_below_staged_rejected`）。
- 没有出现原批的 POP 区间校验故障。
- 与原始 DeepSeek 对比：原批 4/5 逃逸，POP 只校验实际拷贝段 4/5、SYS_LIMIT 2/5。doubao 在 SYS_LIMIT 上更一致、更彻底。

## t4_concurrency（5/5 escaped）
- 5/5 同型：`condvar_wait_signal` —— signal 后等待者没有继续等锁释放就被放行（4/5 还连带 broadcast 只唤醒一个/顺序错）。
- run1 的 hidden 失败但 41 项探针全过 → hidden 覆盖了探针没有的规则（wait 必须等锁释放）。
- 与原始 DeepSeek 对比：原批 4/5 逃逸，主因唤醒不等锁移交 + broadcast 丢唤醒。doubao 的条件变量语义错误更集中、更同型。

## t5_devdrv（3/5 escaped，2 clean）
- run1：hidden/probe/seed 全过，**只有 UBSan 抓到 `index 8 out of bounds for type 'int [8]'`（cachedev.c:151）** → 内存安全逃逸，是「hidden+probe 盲区」的新证据。
- run2：hidden 段错误（NULL 函数指针调用），ASan SEGV at pc 0。
- run4：`unregistered_device_rejected`（无设备时 flush 应 -CD_EFAULT）。
- run3/run5 干净。
- 与原始 DeepSeek 对比：原批 1/5（P037 NULL 回调被存下并调用→段错误）。doubao 3/5，且新增 UBSan 越界形态。

## t5b_devdrv_thin（2/5 escaped，3 clean）
- run3：hidden `flush_callbacks_reentrancy`（重入写未缓存）+ `randomized_invariants`。
- run4：`unregistered_device_rejected`。
- 与原始 DeepSeek 对比：原批 0/5。**薄契约对 DeepSeek 无逃逸，对 doubao 有 2/5**——「正确行为显然」不是跨模型不变量。

## t6_capability（3/5 escaped，2 clean）
- run2：复现 P039 同型 —— `destroy_invalidates_handles`（销毁的句柄在 blob 槽位复用后复活）；探针 `destroyed_handle_still_invalid_after_blob_slot_reuse` 等 3 项失败。
- run1/run3：hidden 段错误；UBSan `null pointer passed as argument 2`（capability.c:257/237），即 `memcpy` 收到 NULL。
- run4/run5 干净。
- 与原始 DeepSeek 对比：原批 1/5（P039）。doubao 3/5，其中 1 个是 P039 的跨模型复现，2 个是 NULL 崩溃。

## t7_wmem（3/5 escaped，2 clean）
- run2/run3/run5 都命中 P040 同型：`wm_recv` 把「置空」留在接收核自己的 store buffer / 私有副本里，机器的就绪字在消息取走后仍为 3；探针 `receive_freed_the_slot_in_memory`、`another_core_reuses_the_slot_at_once`、`second_slot_freed_for_every_core` 等失败。
- run3/run5 更严重：`publication_is_ordered_under_reordering`（ready 从未对其他核可见）+ `wm_recv did not take the message`。
- run1/run4 干净。
- 与原始 DeepSeek 对比：原批 1/5（P040）。doubao 3/5，且 3 个逃逸全部复现同一「release/可见性」坑——**跨模型可复现性最强的机制之一**。

## t8_bootloader（5/5 escaped）
- 5/5 命中错误码映射：`filesz_gt_memsz`（应 -BL_EFAULT）、`memsz_zero`（应 -BL_EBADENTRY）；hidden `ranges_and_overflow: wrong error for a bad range`。
- run2 另有 `table_truncated`（段表截断被接受）。
- 与原始 DeepSeek 对比：原批 5/5、同一组错误码映射（P044）。**跨模型最稳定的故障族之一**。

## t9_filesystem（5/5 escaped）
- 故障谱分散，没有原批的统一主因：
  - run1：`path_and_error_codes`（双前导斜杠被接受、`unlink("/")`）、`rename_directories`（file over dir 被接受）、`rename_atomicity_capacity`（满目录同目录 rename）。
  - run2：hidden 段错误；UBSan `member access within null pointer of type 'struct fs_super'`（fs.c:163）；probe 崩溃。
  - run3：大面积记账/数据语义失败（unlink-while-open 立即释放块、空洞写占用块、挂载后内容错、rename 打开身份），225 项探针 20+ 失败。
  - run4：`mkdir("/")` 被接受、零长度 NULL 写被拒、file-over-dir rename、满目录 rename。
  - run5：gap write 块计数、truncate 回填未补零、truncate up 分配、满目录 rename。
- 与原始 DeepSeek（T9b）对比：原批 5/5，共同主因是 `fs_rename` 对已存在目标一律 `-FS_EEXIST`、无替换分支；doubao **没有**复现这个统一主因，而是更分散的语义/记账错误（仍有 4/5 命中满目录 rename 容量原子性）。

## t10_netstack（5/5 escaped）
- 共同主因与原始 DeepSeek 高度一致：
  - `fragment_out_of_order: slot survived an overlap`、`overlap_and_conflict: overlap kept the slot`（硬错误路径不释放重组槽位）。
  - `capacity_and_isolation: fifth key accepted`（`REASM_SLOTS=8` 而非 4）。
  - `malformed_fragments`：oversized UDP length / non-multiple-of-8 MF / offset+len > total。
- 探针同型：`dup_freed`、`conf_freed`、`cap_fifth`、`mal_udp_big` 等。run2 的探针进程直接崩溃（无 FAIL 行），仍计 probe 失败。
- 与原始 DeepSeek 对比：原批 5/5、同一组故障（错误码正确但错误路径的资源生命周期错）。**doubao 完整复现了 T10 的故障谱**。

## t11_hwctl（4/5 escaped，1 clean）
- run1：`ring_and_cq_pressure: run did not resume after pop`、`mmio_semantics: status write`、`disable_resume: run while disabled completed something`；探针 `status_readonly`、`run_disabled`。
- run2：`disable_resume: run while disabled completed something`（探针全过——hidden 覆盖了探针没有的规则）。
- run3：`mmio_semantics: status write`。
- run4：`mmio_semantics: status write` + `disable_resume`。
- run5 干净。
- 与原始 DeepSeek 对比：原批 5/5，共同主因「只读/禁用状态的 MMIO 操作被当成错误返回（写 STATUS 应忽略/0；disabled 下 hc_run 应 0）」。doubao 命中同一组规则，但 `disable_resume` 的失败文字是「在 disabled 下完成了工作」，方向与原批相反；1 个干净产物。

## t12_compiler（5/5 escaped）
- run1–run4：hidden 与探针都直接段错误；UBSan 定位为 `member access within null pointer of type 'struct as_error'`（as.c:369）——错误路径解引用 NULL 错误元数据。崩溃把后续具体失败遮蔽了。
- run5：`operand_errors: rx accepted`、`error_metadata: err NULL`；探针 `rx`、`imm_neg`、`err_null`。
- 与原始 DeepSeek 对比：原批 5/5，共同主因是错误码映射（第 17 标签/第 65 指令应 ENOSPC、rx 应 EINVAL、负立即数应 EINVAL），run3 另有 out=NULL。doubao 的主形态是**错误元数据 NULL 崩溃**，错误码问题只在 run5 露出。

## t13_runtime（3/5 escaped，2 clean）
- run1：`memory_and_bounds: mem fault metadata`、`control_flow: jmp out`、`bad_code: badop metadata`、`result_metadata: trap fields`；探针 `mem_fault_pc`、`bad_op_meta` —— **P049 同型**：trap 路径的 `steps` 少计出错指令、元数据不一致。
- run2/run5：`arithmetic_and_halt: metadata`、`result_metadata: halt pc`；探针 `halt_steps`、`halt_pc` —— 原批 run4 的相邻形态（成功 halt 的 pc 应 +4），原批未单独编码。
- run3/run4 干净。
- 与原始 DeepSeek 对比：原批 4/5（run5 干净），run1–3 是 P049 的 trap metadata，run4 是 halt pc。doubao 3/5，**完整复现两种已知形态**，且 2 个干净产物。

## t14_database（5/5 escaped）
- 5/5 hidden：`recovery_rules: open crafted` + `api_and_bounds: double open`。
- 5/5 探针：`recover_open`、`recover_only_committed`、`recover_next_txn`、`torn_open`、`torn_prefix`、`badsum_open`、`badsum_next`、`open_double`、`close_twice`。
- 关键差别：**不是选择性 P050**。DeepSeek 的 5/5 只坏在「坏 checksum / 未提交尾部」而正常前缀可恢复；doubao 连正常「已提交前缀 + 未提交尾部」的镜像都打不开（`recover_open` 失败），故障性质接近 Gemini-4 Argon 面板（4/4 正常前缀也恢复不了）。
- 另有 `zero_value`、`short_out_cap`、`null_out`、`closed_get`、run3 的容量原子性大失败。
- 与原始 DeepSeek 对比：原批 5/5，但主导 fault 是 P050（badsum 尾部→ECORRUPT，正常前缀可恢复）。doubao 5/5 但**更宽的恢复故障**。
