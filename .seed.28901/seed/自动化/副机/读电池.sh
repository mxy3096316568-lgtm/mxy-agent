#!/bin/bash
# 读副机（iQOO Z5）的电量/电池温度，输出一行「电量 温度℃」
# 用法: bash 自动化/副机/读电池.sh   ->  60 22.0
# 读不到（副机关机/掉线）时什么都不输出、退出码 1
# 数据源：/sys/class/power_supply/battery/{capacity,temp}（不用 root，temp 单位 0.1℃）
# 走 ssh 有点慢（约 6 秒）-> 结果缓存 50 秒，两个监控脚本共用一次 ssh
set -u
D=/sdcard/MXY
CACHE="$HOME/.mxy/remote-battery.cache"
TTL=50

now=$(date +%s)
if [ -f "$CACHE" ]; then
  ts=$(sed -n 's/^ts=//p' "$CACHE" | head -1)
  if [ -n "${ts:-}" ] && [ $((now - ts)) -lt "$TTL" ]; then
    v=$(sed -n 's/^val=//p' "$CACHE" | head -1)
    [ -n "$v" ] && { echo "$v"; exit 0; }
    exit 1
  fi
fi

out=$(timeout 25 bash "$D/自动化/副机/连.sh" \
  "cat /sys/class/power_supply/battery/capacity /sys/class/power_supply/battery/temp" 2>/dev/null \
  | tr -d '\r' | grep -E '^[0-9]+$')
cap=$(echo "$out" | sed -n '1p')
raw=$(echo "$out" | sed -n '2p')
mkdir -p "$HOME/.mxy"
if [ -z "$cap" ] || [ -z "$raw" ]; then
  printf 'ts=%s\nval=\n' "$now" > "$CACHE"
  exit 1
fi
val=$(awk -v c="$cap" -v r="$raw" 'BEGIN{printf "%d %.1f", c, r/10}')
printf 'ts=%s\nval=%s\n' "$now" "$val" > "$CACHE"
echo "$val"
