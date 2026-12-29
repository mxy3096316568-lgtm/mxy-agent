#!/data/data/com.termux/files/usr/bin/bash
# 每日备份：每天最多跑一次，给 job 6003 每小时叫一次用。
#
# 为什么不用「每天 03:30 跑一次」：安卓周期任务最小 15 分钟，Doze 会把准点任务
# 压后甚至整夜不执行。改成「醒来就检查今天备过没」才稳（跟记账一个思路）。
#
# 门槛：
#   - 3 点之后才动手（半夜在睡觉，别抢 IO）
#   - 今天已经备份过就退出
#   - 只留最近 3 天的备份，更早的自动删（磁盘只剩 15G）
#
# 手动跑（想立刻备份一次）：
#   bash 自动化/部署/每日备份.sh --force

set -u

WS="/sdcard/MXY"
OUT="$WS/04-成品/备份"
LOG="$WS/自动化/部署/备份.log"
STAMP_FILE="$OUT/.last-day"

mkdir -p "$OUT"

echo "[$(date '+%F %T')] 检查 $*" >> "$LOG"

if [ "${1:-}" != "--force" ]; then
    hour=$(date +%H)
    # 10# 防 08/09 被当八进制
    if [ $((10#$hour)) -lt 3 ]; then
        exit 0
    fi
    today=$(date +%F)
    if [ -f "$STAMP_FILE" ] && [ "$(cat "$STAMP_FILE" 2>/dev/null)" = "$today" ]; then
        exit 0
    fi
fi

# 日志别无限长：超过 100KB 只留最后 300 行
if [ -f "$LOG" ]; then
    sz=$(stat -c%s "$LOG" 2>/dev/null || echo 0)
    if [ "$sz" -gt 102400 ]; then
        tail -300 "$LOG" > "$LOG.tmp" && mv "$LOG.tmp" "$LOG"
    fi
fi

echo "[$(date '+%F %T')] 开始备份" >> "$LOG"

# 顺手清临时区：工具原文/参数原文 是内核落盘的中间产物，超过 7 天没意义
for d in "$WS/03-临时/工具原文" "$WS/03-临时/参数原文"; do
    [ -d "$d" ] || continue
    find "$d" -type f -mtime +7 -delete 2>/dev/null
done

if python3 "$WS/自动化/部署/备份.py" >> "$LOG" 2>&1; then
    date +%F > "$STAMP_FILE"
    echo "[$(date '+%F %T')] 备份完成" >> "$LOG"

    # 只留最近 3 份工作区 / 私有文件备份
    for pat in "工作区-*.zip" "私有文件-*.zip"; do
        ls -1t "$OUT"/$pat 2>/dev/null | tail -n +4 | while read -r f; do
            rm -f "$f" && echo "[$(date '+%F %T')] 删旧备份 $(basename "$f")" >> "$LOG"
        done
    done
else
    echo "[$(date '+%F %T')] 备份失败" >> "$LOG"
fi

exit 0
