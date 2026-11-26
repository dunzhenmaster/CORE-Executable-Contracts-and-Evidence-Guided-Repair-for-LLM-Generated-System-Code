#!/bin/bash
# Wait for the Kimi generation workflow driver to exit, then run the full
# independent verification (visible, hidden 1..20 seeds, probe, ASan) and the
# summary. Logs everything for the main controller.
set -u
BATCH="/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/kimi_k28preview_t1_t14/20261115_r01"
PID="${1:?usage: run_verification_after.sh <workflow-pid>}"
LOG="$BATCH/verification_run.log"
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
python3 verify_rerun.py >> "$LOG" 2>&1
RC=$?
python3 summarize.py >> "$LOG" 2>&1
echo "VERIFICATION_EXIT=$RC at $(date -Is)" >> "$LOG"
touch "$BATCH/verification_done.ok"
exit "$RC"
