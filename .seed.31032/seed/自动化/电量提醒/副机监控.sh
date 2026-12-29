#!/data/data/com.termux/files/usr/bin/bash
# 副机(自己)电池监控：读本机 sysfs 电量/温度，跨阈值就 curl 推到主机通知栏
# 用法： bash mxy-battmon.sh           常驻循环（每 60 秒）
#        bash mxy-battmon.sh --once    查一次就退
#        bash mxy-battmon.sh --test    发一条测试通知（验通路）
# 阈值：电量 80/75/40（回差 3%），温度 42/44/45℃（回差 2℃），一次跳多档只报最高档
# 主机通知服务： http://__HOST_IP__:8788/notify  header X-Token
# 状态/日志： ~/.mxy/battmon.state  ~/.mxy/battmon.log
# 保活： 由 /data/adb/modules/termux-guard/service.sh 每 30 秒探一次拉起

set -u
[ -z "${HOME:-}" ] || [ ! -d "$HOME" ] && HOME=/data/data/com.termux/files/home; export HOME
HOST_URL="http://__HOST_IP__:8788/notify"
# token 不写死：读 ~/.mxy/notify-token（主机上已有；副机要自己放一份同内容的文件）
TOKEN="$(cat "$HOME/.mxy/notify-token" 2>/dev/null)"
export PREFIX=/data/data/com.termux/files/usr
export PATH="$PREFIX/bin:$PATH"
INTERVAL=60
BPIDF="$HOME/.mxy/battmon.pid"
STATE="$HOME/.mxy/battmon.state"
LOG="$HOME/.mxy/battmon.log"
CAP_SYS=/sys/class/power_supply/battery/capacity
TEMP_SYS=/sys/class/power_supply/battery/temp
B_THRESH="80 75 40"
B_HYST=3
T_THRESH="42 44 45"
T_HYST=2

mkdir -p "$HOME/.mxy"
log(){ printf '[%s] %s\n' "$(date '+%F %T')" "$*" >> "$LOG"; }
trim(){ [ "$(wc -c < "$LOG" 2>/dev/null || echo 0)" -gt 131072 ] && { tail -n 300 "$LOG" > "$LOG.t"; mv -f "$LOG.t" "$LOG"; }; }

# 通知：$1 标题 $2 正文 $3 震动 $4 优先级
notify(){
  local rc
  curl -s -m 10 -o /dev/null -w '%{http_code}' -X POST "$HOST_URL" \
    -H "X-Token: $TOKEN" \
    --data-urlencode "title=$1" --data-urlencode "body=$2" \
    -d "vibrate=$3" -d "prio=${4:-high}" -d "icon=remote-alert" > "$HOME/.mxy/notify.rc" 2>/dev/null
  rc=$(cat "$HOME/.mxy/notify.rc" 2>/dev/null)
  log "notify「$1」http=$rc"
}

get_kv(){ sed -n "s/^$1=//p" "$STATE" 2>/dev/null | head -1; }
set_kv(){
  local f="$STATE.tmp"
  touch "$STATE"
  grep -v "^$1=" "$STATE" > "$f" 2>/dev/null
  echo "$1=$2" >> "$f"
  mv -f "$f" "$STATE"
}
# 整数比较
lt(){ [ "$1" -lt "$2" ]; }
le(){ [ "$1" -le "$2" ]; }
gt(){ [ "$1" -gt "$2" ]; }
# 小数比较（温度）
dgt(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a>b)}'; }
dle(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a<=b)}'; }

read_cap(){ cat "$CAP_SYS" 2>/dev/null | tr -d '\r\n ' | head -c 4; }
read_temp(){ awk '{printf "%.1f", $1/10}' "$TEMP_SYS" 2>/dev/null; }

check_batt(){
  local cap last t d abs fired
  cap=$(read_cap)
  case "$cap" in ''|*[!0-9]*) log "读不到电量，跳过"; return 0;; esac
  last=$(get_kv last_batt)
  if [ -z "$last" ]; then set_kv last_batt "$cap"; log "初始化电量 last=$cap"; return 0; fi

  for t in $B_THRESH; do
    d=$((cap - t)); abs=$d; [ "$abs" -lt 0 ] && abs=$((-abs))
    if [ "$(get_kv "armed_b_$t")" = "0" ] && [ "$abs" -ge "$B_HYST" ]; then
      set_kv "armed_b_$t" 1; log "电量重新武装 $t% (当前 $cap%)"
    fi
  done

  fired=""
  for t in $B_THRESH; do
    if { [ "$last" -gt "$t" ] && [ "$cap" -le "$t" ]; } || { [ "$last" -lt "$t" ] && [ "$cap" -ge "$t" ]; }; then
      [ "$(get_kv "armed_b_$t")" = "1" ] && fired="$t"
    fi
  done

  if [ -n "$fired" ]; then
    if [ "$cap" -le "$fired" ]; then
      notify "🔋 副机电量 ${cap}%" "副机电量降到 ${fired}% 以下了" "0,250" high
    else
      notify "🔋 副机电量 ${cap}%" "副机电量回到 ${fired}% 以上了" "0,200" high
    fi
    # 标已报：该档及以上都标 0
    local t2
    for t2 in $B_THRESH; do
      if [ "$t2" -ge "$fired" ]; then set_kv "armed_b_$t2" 0; fi
    done
  fi
  set_kv last_batt "$cap"
}

check_temp(){
  local t1 last fired t
  t1=$(read_temp)
  case "$t1" in ''|*[!0-9.]*) log "读不到温度，跳过"; return 0;; esac
  last=$(get_kv last_temp)
  if [ -z "$last" ]; then set_kv last_temp "$t1"; log "初始化温度 last=$t1"; return 0; fi

  for t in $T_THRESH; do
    if [ "$(get_kv "armed_t_$t")" = "0" ] && dle "$t" "$last" ; then :; fi
    # 降回 t-2 以下就重新武装
    awk -v cur="$t1" -v t="$t" -v h="$T_HYST" 'BEGIN{exit !(cur <= t - h)}' \
      && [ "$(get_kv "armed_t_$t")" = "0" ] && { set_kv "armed_t_$t" 1; log "温度重新武装 $t℃ (当前 $t1)"; }
  done

  fired=""
  for t in $T_THRESH; do
    if dgt "$t1" "$t" || dle "$t1" "$t" ; then :; fi
    # 向上跨过：last <= t 且 t1 > t
    if ! dgt "$last" "$t" && dgt "$t1" "$t"; then
      [ "$(get_kv "armed_t_$t")" = "1" ] && fired="$t"
    fi
  done

  if [ -n "$fired" ]; then
    if [ "$fired" = "45" ]; then
      notify "🌡️ 副机温度 ${t1}℃" "到 ${fired}℃ 了，偏高，注意散热" "0,400,200,400" max
    else
      notify "🌡️ 副机温度 ${t1}℃" "超过 ${fired}℃ 了" "0,250" high
    fi
    for t in $T_THRESH; do
      if [ "$t" -ge "$fired" ]; then set_kv "armed_t_$t" 0; fi
    done
  fi
  set_kv last_temp "$t1"
}

check_once(){ check_batt; check_temp; trim; }

case "${1:-}" in
  --once) check_once ;;
  --test) notify "📡 副机通知测试" "这条是从副机(iQOO Z5)发到主机的" "0,300" high ;;
  *)
    if [ -f "$BPIDF" ]; then
      old=$(cat "$BPIDF" 2>/dev/null)
      if [ -n "${old:-}" ] && [ "$old" != "$$" ] && kill -0 "$old" 2>/dev/null; then
        log "已有实例 pid=$old，退出"; exit 0
      fi
    fi
    echo $$ > "$BPIDF"
    trap 'rm -f "$BPIDF"' EXIT
    log "battmon 启动 pid=$$ 电量阈值=[$B_THRESH] 温度阈值=[$T_THRESH] 间隔=${INTERVAL}s"
    while true; do
      check_once
      sleep "$INTERVAL"
    done
    ;;
esac
