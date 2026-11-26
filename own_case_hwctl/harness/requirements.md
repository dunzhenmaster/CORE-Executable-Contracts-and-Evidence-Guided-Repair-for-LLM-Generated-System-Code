# 契约与隐藏套件要求：minimal DMA controller（T11）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/hc.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 状态与初始化

1. `hc_init` 清空一切：disabled、irq_en=0、pending=0、irq=0、done=0、ring/CQ 空。
2. 设备状态是**控制器所有权**：descriptor 只在 ring 里；completion 只在 CQ 里；设备不碰 buffer 内容。

## 2. MMIO

3. `CTRL` 读回 `ENABLE|IRQ_EN`；写：bit1 RESET 优先——清空全部状态并 disabled（即使同一次写也置了
   ENABLE）；否则 bit0 更新 enable、bit2 更新 irq_en，其他位忽略。清 enable **不清** ring/CQ/pending/
   completion，重新 enable 后继续。
4. `STATUS` 只读：bit0 = ring 非空；bits16..23 = 已完成计数（mod 256）；写入被忽略。
5. `DOORBELL` 写任意值：仅当 enabled 时置 pending=1；disabled 时忽略（不改变 pending）；读回 0。
6. `IRQ`：完成且 irq_en 时置 bit0；写 bit0 清除；其他位忽略；reset 清除；读回当前值。
7. `ERROR` 只读 0；未知 offset 读 0、写忽略。MMIO 写返回 0（本任务没有写错误码）。
8. 多次 doorbell 合并为一个 pending（不是计数）。

## 3. submit

9. 仅 enabled 时接受；disabled → `-HC_EINVAL`。
10. `len == 0` → `-HC_EINVAL`；`addr + len > HC_WINDOW`（64 位计算，防 uint32 回绕）→ `-HC_EINVAL`。
11. ring 已有 4 个 descriptor → `-HC_EBUSY`；失败不改变 ring。
12. submit 只入队，不处理；必须有 doorbell 后 `hc_run` 才推进。

## 4. run

13. disabled、`max == 0`、或 pending=0 → 返回 0，不消费任何 descriptor。
14. 在 `max`、ring 非空、CQ 未满三个条件都成立时：取 ring 队首，push completion `(addr, 0)`，
    done++（mod 256），irq_en 时置 IRQ，释放 ring 槽位；返回完成数。
15. CQ 满时**不消费** ring，返回已完成数（可能为 0），pending 保持；pop 一个后可以继续。
16. 一次 run 把 ring 清空后 pending=0；因 max 或 CQ 满提前停止时 pending 保持 1。
17. 每个 descriptor 恰好完成一次；ring 槽位完成后可被新 submit 复用。

## 5. pop

18. `addr`/`status` 为 NULL → `-HC_EINVAL`（即使 CQ 为空）；CQ 空 → 0；否则 1，按提交完成顺序
    给出 `(addr, status=0)`。

## 6. reset 与错误优先级

19. RESET 丢弃 ring 中未处理的 descriptor、CQ 中未 pop 的 completion、pending、irq、done 计数，
    并 disabled；buffer 内容不受影响（本任务不碰 buffer）。
20. submit 的错误优先级：disabled → len → 范围 → ring 满。pop 先判 NULL 再判空。
21. 不得使用系统分配器、线程、信号、原子操作/内存屏障；不得写宿主文件系统。

## 7. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `submit_and_doorbell` | 无 doorbell 不处理；doorbell 后顺序完成；done/IRQ/busy |
| `ring_and_cq_pressure` | ring 满 EBUSY；CQ 满不消费 ring；pop 后继续；顺序 |
| `reset_lifecycle` | reset 丢弃 ring/CQ/pending/irq/done；disabled；reset 后 doorbell 无效 |
| `mmio_semantics` | STATUS 只读、busy/done 位；DOORBELL 读 0；IRQ W1C；未知 offset |
| `disable_resume` | disable 保留 ring/pending；run 无效；submit EINVAL；doorbell 忽略；re-enable 续跑 |
| `submit_validation_and_atomicity` | disabled/len/范围/回绕 EINVAL；失败不改 ring；pop NULL；reset 丢弃 |
