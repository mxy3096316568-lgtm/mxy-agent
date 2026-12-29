#!/data/data/com.termux/files/usr/bin/bash
# 由 termux-job-scheduler 每 15 分钟拉起一次。
# 干两件事：
#   1. 补封账：usage.log 里任何「已经过去、但没封账」的日期都封上。
#      这样不管手机是 0 点关机、早上才开机，还是被 Doze 压后几小时，
#      只要还醒着就会把缺的补上，不会漏天。
#   2. 刷今天的实时数字（如果白天没开过 AI 就不用管）。
#
# 为什么不用「每天 00:30 跑一次」：
#   安卓的周期任务最小间隔 15 分钟，而且 Doze 会把准点任务压后
#   甚至整夜不执行。硬等某个时刻必然漏。改成「醒来就检查缺什么」
#   才稳。
#
# 注意：bash 变量名只能用 ASCII，别用中文。

set -u

SRC="/sdcard/MXY/自动化/用量日志"
LOG="$SRC/定时任务.log"

mkdir -p "$SRC"

cd "$SRC" || exit 1

# --catchup 自己判断有没有活要干，没活的话几乎零开销
if python3 记账.py --catchup >>"$LOG" 2>&1; then
    # 日志别无限长，超过 200KB 就只留最后 500 行
    sz=$(stat -c%s "$LOG" 2>/dev/null || echo 0)
    if [ "$sz" -gt 204800 ]; then
        tail -500 "$LOG" > "$LOG.tmp" && mv "$LOG.tmp" "$LOG"
    fi
else
    echo "[$(date '+%F %T')] 封账失败" >> "$LOG"
fi

exit 0