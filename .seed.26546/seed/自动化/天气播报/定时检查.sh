#!/data/data/com.termux/files/usr/bin/bash
# 由 termux-job-scheduler 每 15 分钟拉起一次。
# 今天是 6 点以后、且还没发过，才真正抓天气发通知，其余时刻立刻退出。
# 说明：安卓 Doze 会把周期任务压后（实测 06:00 变成了 06:30），
#       所以判断条件用「>= 06 点」而不是「正好 06 点这一小时」，
#       宁可晚一点也不能整天不发。
# 注意：bash 变量名只能用 ASCII，别用中文。

set -u

SRC="/sdcard/MXY/自动化/天气播报"
STAMP="/sdcard/MXY/03-临时/.weather-sent-$(date +%Y%m%d)"
LOG="/sdcard/MXY/03-临时/天气播报.log"
NOW_H=$(date +%H)

# 还没到 6 点，直接走人（不产生任何成本）
[ "$NOW_H" -ge 6 ] || exit 0

# 今天已经发过，走人
[ -e "$STAMP" ] && exit 0

cd "$SRC" || exit 1
if python 每日天气.py --now >>"$LOG" 2>&1; then
    : > "$STAMP"
    echo "[$(date '+%F %T')] 定时任务发送成功（$NOW_H 点补发）" >> "$LOG"
else
    echo "[$(date '+%F %T')] 定时任务失败，等下次拉起重试" >> "$LOG"
fi