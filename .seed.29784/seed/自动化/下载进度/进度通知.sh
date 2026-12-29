#!/data/data/com.termux/files/usr/bin/bash
# 下载进度→通知栏（同 id 原地刷新，跑完自己退出）
# 用法：bash 自动化/下载进度/进度通知.sh <文件路径> <总字节数> [标题]
# 例：  bash 自动化/下载进度/进度通知.sh /sdcard/Download/qwen-lightning/qwen-lightning-4step-Q4_K_M.gguf 4199565120 "千问4步 Q4_K_M"
# 后台跑：setsid nohup bash .../进度通知.sh <文件> <总字节> >/dev/null 2>&1 &

F="$1"; TOTAL="$2"; TITLE="${3:-下载中}"
ID=mxy-download
INTERVAL="${INTERVAL:-3}"
STALL=10          # 连续多少次没涨（×INTERVAL 秒）就判定结束

size() { stat -c %s "$F" 2>/dev/null || echo 0; }
fmt() { awk -v b="$1" 'BEGIN{ if (b>=1073741824) printf "%.2fG", b/1073741824; else printf "%.0fM", b/1048576 }'; }

prev=$(size); last_change=$(date +%s); stall=0
while true; do
  sleep "$INTERVAL"
  cur=$(size)
  now=$(date +%s)
  if [ "$cur" != "$prev" ]; then
    stall=0; last_change=$now
  else
    stall=$((stall + 1))
  fi
  pct=$(awk -v c="$cur" -v t="$TOTAL" 'BEGIN{ if (t>0) printf "%d", c*100/t; else print 0 }')
  # 速度：按上次变化到现在的平均
  dt=$(( now - last_change )); [ "$dt" -lt 1 ] && dt=1
  spd=$(( (cur - prev) / dt )); [ "$spd" -lt 0 ] && spd=0
  remain=""
  if [ "$spd" -gt 0 ] && [ "$TOTAL" -gt "$cur" ]; then
    eta=$(( (TOTAL - cur) / spd ))
    remain=" · 剩 $((eta/60))分$((eta%60))秒"
  fi
  termux-notification --id "$ID" --ongoing --alert-once --priority low \
    --title "$TITLE  $pct%" \
    --content "$(fmt "$cur") / $(fmt "$TOTAL") · $(awk -v s="$spd" 'BEGIN{printf "%.1f", s/1048576}') MB/s$remain" \
    >/dev/null 2>&1
  if [ "$stall" -ge "$STALL" ]; then break; fi
  prev=$cur
done

# 收尾：判定是否下完
cur=$(size)
if [ "$TOTAL" -gt 0 ] && [ "$cur" -ge "$TOTAL" ]; then
  termux-notification --id "$ID" --alert-once --priority default \
    --title "$TITLE 下载完成" --content "共 $(fmt "$cur")" >/dev/null 2>&1
else
  termux-notification --id "$ID" --alert-once --priority default \
    --title "$TITLE 下载中断" --content "停在 $(fmt "$cur") / $(fmt "$TOTAL")" >/dev/null 2>&1
fi
