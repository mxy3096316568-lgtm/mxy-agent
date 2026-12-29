#!/system/bin/sh
# Termux 常驻守卫 v3.0 —— 心跳保活 sshd(2223) + Tailscale VPN
# 循环写在前台（Magisk 用 /system/bin/sh 直接跑 service.sh，派生出去会被信号带走）
# 日志 /data/local/tmp/termux-guard.log
# 回退：删 /data/adb/modules/termux-guard 后重启

LOG=/data/local/tmp/termux-guard.log
HB=/data/local/tmp/termux-guard.heartbeat
BB=/data/adb/magisk/busybox
PATH=/data/adb/magisk/busybox:/system/bin:/system/xbin:$PATH
TERMUX_UID=10249
THOME=/data/data/com.termux/files/home
PREFIX=/data/data/com.termux/files/usr
SSHD=$PREFIX/bin/sshd
SSHD_PORT=2223
INTERVAL=30
VPN_IP=__TAILSCALE_IP__
VPN_FAIL_MAX=3
VPN_COOLDOWN=120
ALIVE_EVERY=20
BATT=$THOME/mxy-battmon.sh
BPID=$THOME/.mxy/battmon.pid

log(){ echo "$(date '+%F %T') $*" >> "$LOG"; }
trim_log(){ [ "$(wc -c < "$LOG" 2>/dev/null || echo 0)" -gt 262144 ] && { tail -n 400 "$LOG" > "$LOG.tmp" && mv -f "$LOG.tmp" "$LOG"; }; }
sshd_ok(){ $BB nc -w 3 127.0.0.1 $SSHD_PORT < /dev/null 2>/dev/null | grep -q '^SSH-'; }
vpn_ok(){
  $BB ifconfig tun0 2>/dev/null | grep -q 'inet addr:100\.' || return 1
  $BB nc -w 4 $VPN_IP 80 < /dev/null > /dev/null 2>&1 || return 1
  return 0
}
start_sshd(){
  su $TERMUX_UID -c "cd $THOME && $SSHD -p $SSHD_PORT" >> "$LOG" 2>&1
}
batt_ok(){ p=$(cat "$BPID" 2>/dev/null); [ -n "$p" ] && kill -0 "$p" 2>/dev/null; }
start_batt(){
  [ -f "$BATT" ] || return 0
  su $TERMUX_UID -c "HOME=$THOME; export HOME; cd $THOME && PATH=$PREFIX/bin:/system/bin:\$PATH $PREFIX/bin/bash $BATT" >> "$LOG" 2>&1 &
  sleep 2
  batt_ok && log "battmon revived pid=$(cat "$BPID" 2>/dev/null)" || log "battmon revive FAILED"
}
revive_vpn(){
  # 先试 START_VPN 服务；进程整个没了就再开一次界面
  am start-service -n com.tailscale.ipn/.IPNService -a com.tailscale.ipn.START_VPN >> "$LOG" 2>&1
  if ! pidof com.tailscale.ipn > /dev/null 2>&1; then
    am start -n com.tailscale.ipn/.MainActivity >> "$LOG" 2>&1
  fi
}
pin_adj(){
  for pid in $(pidof "$1" 2>/dev/null); do
    [ "$(cat /proc/$pid/oom_score_adj 2>/dev/null)" = "-1000" ] && continue
    echo -1000 > /proc/$pid/oom_score_adj 2>/dev/null && log "pin $1($pid) -> -1000"
  done
}

until [ "$(getprop sys.boot_completed)" = "1" ]; do sleep 2; done
sleep 5
log "guard v3.2 start (sshd:$SSHD_PORT vpn:$VPN_IP every ${INTERVAL}s)"

# 看门狗：盯着这个脚本的心跳，本脚本死了它重启（已在跑就不重复起）
WD=/data/adb/modules/termux-guard/watchdog.sh
if [ -f "$WD" ] && ! pgrep -f "$WD" > /dev/null 2>&1; then
  setsid /system/bin/sh "$WD" >> "$LOG" 2>&1 < /dev/null &
  log "watchdog launched"
fi

# 开机后：点亮屏幕、解掉锁屏、插电常亮（摘屏也不影响，纯设置）
settings put system screen_off_timeout 2147483647 2>/dev/null
settings put secure stay_on_while_plugged_in 7 2>/dev/null
settings put secure lockscreen.disabled 1 2>/dev/null
input keyevent 224 2>/dev/null
wm dismiss-keyguard 2>/dev/null
svc power stayon true 2>/dev/null
log "boot wake+unlock done"

# 解除 Termux 后台限制（幂等）
appops set com.termux RUN_ANY_IN_BACKGROUND allow 2>/dev/null
cmd deviceidle whitelist +com.termux > /dev/null 2>&1
am set-standby-bucket com.termux active > /dev/null 2>&1

vpn_fail=0
last_sshd_try=0
last_vpn_try=0
n=0
while true; do
  now=$(date +%s)
  echo "$now" > "$HB"
  n=$((n + 1))

  # --- sshd 心跳 ---
  if sshd_ok; then
    v="ok"
  else
    v="DOWN"
    if [ $((now - last_sshd_try)) -ge 60 ]; then
      last_sshd_try=$now
      start_sshd
      sleep 2
      sshd_ok && { v="revived"; log "sshd revived pid=$(pidof sshd)"; } || log "sshd revive FAILED"
    fi
  fi

  # --- VPN 心跳：连续 3 次不通才动手（避免一次抖动就误重启） ---
  if vpn_ok; then
    vpn_fail=0
    vp="ok"
  else
    vpn_fail=$((vpn_fail + 1))
    vp="fail$vpn_fail"
    if [ "$vpn_fail" -ge "$VPN_FAIL_MAX" ] && [ $((now - last_vpn_try)) -ge "$VPN_COOLDOWN" ]; then
      last_vpn_try=$now
      log "vpn down x$vpn_fail -> revive"
      revive_vpn
      sleep 5
      if vpn_ok; then vpn_fail=0; vp="revived"; log "vpn revived"; else log "vpn revive FAILED"; fi
    fi
  fi

  # --- 副机电量/温度监控心跳（mxy-battmon.sh，掉线就拉） ---
  if batt_ok; then
    bt="ok"
  else
    bt="DOWN"
    start_batt
    batt_ok && bt="revived"
  fi

  # --- 钉 oom_score_adj ---
  pin_adj sshd
  pin_adj com.tailscale.ipn

  # --- 心跳日志（每 ALIVE_EVERY 轮写一行，别把日志刷爆） ---
  if [ $((n % ALIVE_EVERY)) -eq 0 ]; then
    log "alive sshd=$v vpn=$vp batt=$bt"
  fi
  trim_log
  sleep "$INTERVAL"
done
