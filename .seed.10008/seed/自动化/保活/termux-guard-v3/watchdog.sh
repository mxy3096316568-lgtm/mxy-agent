#!/system/bin/sh
# termux-guard 看门狗：监测 service.sh 的心跳，停了就把它拉起来
# 自检心跳写在 /data/local/tmp/termux-guard-watchdog.heartbeat
BB=/data/adb/magisk/busybox
PATH=/data/adb/magisk/busybox:/system/bin:/system/xbin:$PATH
MOD=/data/adb/modules/termux-guard
HB=/data/local/tmp/termux-guard.heartbeat
WDHB=/data/local/tmp/termux-guard-watchdog.heartbeat
LOG=/data/local/tmp/termux-guard.log
STALE=150

until [ "$(getprop sys.boot_completed)" = "1" ]; do sleep 2; done
sleep 10
echo "$(date '+%F %T') watchdog start" >> "$LOG"

while true; do
  now=$(date +%s)
  echo "$now" > "$WDHB"
  last=$(cat "$HB" 2>/dev/null || echo 0)
  case "$last" in ''|*[!0-9]*) last=0 ;; esac
  if [ $((now - last)) -gt "$STALE" ]; then
    echo "$(date '+%F %T') watchdog: guard heartbeat stale $((now - last))s -> restart" >> "$LOG"
    pkill -f "$MOD/service.sh" 2>/dev/null
    sleep 1
    setsid /system/bin/sh "$MOD/service.sh" >> "$LOG" 2>&1 < /dev/null &
    sleep 3
  fi
  [ "$(wc -c < "$LOG" 2>/dev/null || echo 0)" -gt 262144 ] && { tail -n 400 "$LOG" > "$LOG.tmp" && mv -f "$LOG.tmp" "$LOG"; }
  sleep 30
done
