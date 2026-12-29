#!/data/data/com.termux/files/usr/bin/bash
# AI 早/晚报 定时入口。由 termux-job-scheduler 每 15 分钟拉起（job 6007）。
# 逻辑：按顺序看哪个时段已经到点、今天还没发过 → 跑一次；跑完就退出。
# 安卓 Doze 会把周期任务压后，所以用「>= 时点」而不是「正好这个小时」，
# 宁可晚一点，也不能整天不发。启动器在 ~/.local/bin/ai-daily-check.sh。

set -u

SRC="/sdcard/MXY/自动化/AI早报"
STATE="$HOME/.mxy/ai-daily"
LOG="$SRC/定时.log"
NOW_HM=$(date +%H:%M)
TODAY=$(date +%Y%m%d)

for spec in "morning 07:30" "night 20:30"; do
    slot="${spec% *}"
    turn="${spec#* }"

    # 还没到点，看下一个时段
    [ "$NOW_HM" \< "$turn" ] && continue
    # 这个时段今天已经发过，看下一个
    [ -e "$STATE/.sent-$TODAY-$slot" ] && continue

    echo "[$(date '+%F %T')] 触发 $slot" >> "$LOG"
    if python3 "$SRC/ai早报.py" --slot "$slot" >> "$LOG" 2>&1; then
        exit 0
    fi
    echo "[$(date '+%F %T')] $slot 失败，等下次拉起重试" >> "$LOG"
    exit 1
done

exit 0
