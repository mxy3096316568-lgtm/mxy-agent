#!/data/data/com.termux/files/usr/bin/bash
# GitHub 好玩的 定时入口。由 termux-job-scheduler 每 15 分钟拉起（job 6008）。
# 逻辑：过了 06:00 且今天还没发过 → 跑一次；跑完就退出。
# 启动器在 ~/.local/bin/gh-fun-check.sh（/sdcard 是 noexec，入口得放 Termux 私有目录）。

set -u

SRC="/sdcard/MXY/自动化/GitHub好玩的"
STATE="$HOME/.mxy/gh-fun"
LOG="$SRC/定时.log"
NOW_HM=$(date +%H:%M)
TODAY=$(date +%Y%m%d)

[ "$NOW_HM" \< "06:00" ] && exit 0
[ -e "$STATE/.sent-$TODAY" ] && exit 0

echo "[$(date '+%F %T')] 触发" >> "$LOG"
if python3 "$SRC/gh好玩.py" >> "$LOG" 2>&1; then
    exit 0
fi
echo "[$(date '+%F %T')] 失败，等下次拉起重试" >> "$LOG"
exit 1
