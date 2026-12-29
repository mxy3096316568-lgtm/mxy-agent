#!/data/data/com.termux/files/usr/bin/bash
# 电量提醒：电量跨过 80% / 75% / 40% 时发一条通知（每档只报一次，带回差防抖）
#
# 用法：
#   bash 自动化/电量提醒/电量提醒.sh          常驻（每 60 秒查一次，写 pid 文件）
#   bash 自动化/电量提醒/电量提醒.sh --once   只查一次（调试用）
#   bash 自动化/电量提醒/电量提醒.sh --test   发一条测试通知
#
# 状态：~/.mxy/battery-alert.state   pid：~/.mxy/battery-alert.pid
# 保活：自动化/电量提醒/拉起.sh，由 job 6004 每 15 分钟 + 开机 + 每轮钩子拉起
# 变量名只用 ASCII（bash 中文变量名会静默失效）

set -u
STATE="$HOME/.mxy/battery-alert.state"
PIDF="$HOME/.mxy/battery-alert.pid"
LOG="$HOME/.mxy/battery-alert.log"
INTERVAL=60
HYST=3                 # 回差：离阈值 ≥3% 才重新允许提醒
THRESH="80 75 40"

mkdir -p "$HOME/.mxy"
log(){ printf '[%s] %s\n' "$(date '+%F %T')" "$*" >> "$LOG"; }

# 读的是副机（iQOO Z5，Tailscale __PEER_IP__）的电量，不是本机
read_cap(){
  bash /sdcard/MXY/自动化/副机/读电池.sh 2>/dev/null | awk '{print $1}' | head -1
}

notify(){ # $1 标题 $2 正文 $3 震动
  timeout 15 termux-notification -t "$1" -c "$2" -i battery-alert \
    --channel mxy --vibrate "$3" --priority high >/dev/null 2>&1
  log "通知「$1」rc=$?"
}

armed_of(){ # $1 阈值 -> 0/1（没记录默认 1）
  local v
  v=$(sed -n "s/^armed_$1=//p" "$STATE" 2>/dev/null | head -1)
  echo "${v:-1}"
}
set_kv(){ # $1 key $2 value
  local f="$STATE.tmp"
  touch "$STATE"
  grep -v "^$1=" "$STATE" > "$f" 2>/dev/null
  echo "$1=$2" >> "$f"
  mv -f "$f" "$STATE"
}

check_once(){
  local cap last t d abs crossed fired_t="" fired_cap=""
  cap=$(read_cap)
  [ -z "$cap" ] && { log "读不到电量，跳过"; return 0; }
  last=$(sed -n 's/^last=//p' "$STATE" 2>/dev/null | head -1)
  if [ -z "$last" ]; then
    set_kv last "$cap"
    log "初始化 last=$cap"
    return 0
  fi

  # 重新武装：离阈值 ≥ HYST
  for t in $THRESH; do
    d=$((cap - t)); abs=$d; [ "$abs" -lt 0 ] && abs=$((-abs))
    if [ "$(armed_of "$t")" = "0" ] && [ "$abs" -ge "$HYST" ]; then
      set_kv "armed_$t" 1
      log "重新武装 $t% (当前 $cap%)"
    fi
  done

  # 跨过阈值 + 已武装 -> 记下要报的（取最接近当前值的一个）
  for t in $THRESH; do
    crossed=0
    if [ "$last" -gt "$t" ] && [ "$cap" -le "$t" ]; then crossed=1; fi
    if [ "$last" -lt "$t" ] && [ "$cap" -ge "$t" ]; then crossed=1; fi
    if [ "$crossed" = 1 ] && [ "$(armed_of "$t")" = "1" ]; then
      fired_t="$t"; fired_cap="$cap"
    fi
  done

  if [ -n "$fired_t" ]; then
    if [ "$fired_cap" -le "$fired_t" ]; then
      notify "🔋 电量 ${fired_cap}%" "电量降到 ${fired_t}% 以下（当前 ${fired_cap}%）" "0,200"
    else
      notify "🔋 电量 ${fired_cap}%" "电量充到 ${fired_t}%（当前 ${fired_cap}%）" "0,200"
    fi
    for t in $THRESH; do
      [ "$t" = "$fired_t" ] || continue
      set_kv "armed_$t" 0
    done
  fi

  set_kv last "$cap"
}

case "${1:-}" in
  --once)
    check_once
    ;;
  --test)
    notify "🔋 电量提醒 测试" "这条是测试消息，看到说明通知栏通了" "0,200"
    ;;
  *)
    # 已有实例就不重复起
    if [ -f "$PIDF" ]; then
      old=$(cat "$PIDF" 2>/dev/null)
      if [ -n "${old:-}" ] && [ "$old" != "$$" ] && kill -0 "$old" 2>/dev/null; then
        log "已有实例 pid=$old，退出"
        exit 0
      fi
    fi
    echo $$ > "$PIDF"
    trap 'rm -f "$PIDF"' EXIT
    log "启动 pid=$$ 阈值=$THRESH 间隔=${INTERVAL}s"
    while true; do
      check_once
      sleep "$INTERVAL"
    done
    ;;
esac
