# Astra 复用单元归档（2026-11-17 替换）

用户决定：面板不再混报 "GPT family (sol+astra)"，把 3 个复用自其他 agent
gpt-6-astra 批次的单元用 openai/gpt-6.1-sol$enabled 重新生成并覆写，
使整个 40 单元面板来自同一模型。原始 astra 产物不删除，归档于此。

归档单元（原 source=gpt-6-astra-reused）：
- allocator baseline replicate-01  sha256 b1a18b500d2315b4f7f8c1b26113001a2adacc05f240f1da24badbc544bbaf6b  原判定 PASS
- allocator contract replicate-01  sha256 eb2ab28f2b49e7a4124cd84da708c3452d93d4f19597f89e02d8e0a19f34a8c3  原判定 PASS
- syscall   baseline replicate-01  sha256 91aa71f315211e2dbbb09315289eabae0552b3cd9d95edb67bb5d6d908127a02  原判定 FAIL（privilege;randomized_invariants）

归档时间（UTC）：2026-11-17T12:51:38.633214+00:00
新生成根目录：/tmp/20261117_gpt61sol_replace_astra
提示词/契约/输入/harness 与原批次逐字相同（哈希见批次 MANIFEST.json，本脚本运行时已复核）。
另存 contract_effect_gpt_r01/ 原始 astra 工作区副本于 contract_effect_gpt_r01_units/。
