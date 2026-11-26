#!/bin/bash
# Wait for the A0/A1 generation workflow to exit, then freeze and verify all
# 40 units with the full gate set. The main controller reads the log/CSV and
# decides the repair queue.
set -u
BATCH="/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01"
PID="${1:?usage: run_verification_generation.sh <workflow-pid>}"
LOG="$BATCH/logs/verification_generation.log"
echo "watching workflow pid $PID at $(date -Is)" > "$LOG"
WAITED=0
while kill -0 "$PID" 2>/dev/null; do
  sleep 60
  WAITED=$((WAITED + 60))
  if [ "$WAITED" -ge 28800 ]; then
    echo "gave up waiting after 8h at $(date -Is)" >> "$LOG"
    break
  fi
done
echo "workflow pid gone at $(date -Is), waited ${WAITED}s" >> "$LOG"
cd "$BATCH" || exit 1
python3 verify_contract_effect.py >> "$LOG" 2>&1
RC=$?
echo "VERIFICATION_EXIT=$RC at $(date -Is)" >> "$LOG"
touch "$BATCH/logs/verification_generation.done"
exit "$RC"
