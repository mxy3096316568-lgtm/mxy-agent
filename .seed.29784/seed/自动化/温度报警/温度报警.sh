#!/data/data/com.termux/files/usr/bin/bash
# 温度报警：电池温度超过 42 / 44 / 45 ℃ 时各报一次（45℃ 高优先级，长震动）
# 一次跳太多只报最高那一档；降回来 2℃ 才重新武装该档
#
# 用法：
#   bash 自动化/温度报警/温度报警.sh          常驻（每 60 秒查一次，写 pid 文件）
#   bash 自动化/温度报警/温度报警.sh --once   只查一次（调试用）
#   bash 自动化/温度报警/温度报警.sh --test   发一条测试通知
#
# 状态：~/.mxy/temp-alert.state   pid：~/.mxy/temp-alert.pid
# 保活：自动化/温度报警/拉起.sh，由 job 6005 每 15 分钟 + 开机 + 每轮钩子拉起
# 变量名只用 ASCII（bash 中文变量名会静默失效）

set -u
STATE="$HOME/.mxy/temp-alert.state"
PIDF="$HOME/.mxy/temp-alert.pid"
LOG="$HOME/.mxy/temp-alert.log"
INTERVAL=60
HYST=2                 # 回差：降回阈值以下 2℃ 才重新武装
THRESH="42 44 45"

mkdir -p "$HOME/.mxy"
log(){ printf '[%s] %s\n' "$(date '+%F %T')" "$*" >> "$LOG"; }

# 读的是副机（iQOO Z5，Tailscale __PEER_IP__）的电池温度，不是本机
read_temp(){
  bash /sdcard/MXY/自动化/副机/读电池.sh 2>/dev/null | awk '{print $2}' | head -1
}

notify(){ # $1 标题 $2 正文 $3 震动 $4 优先级
  timeout 15 termux-notification -t "$1" -c "$2" -i temp-alert \
    --channel mxy --vibrate "$3" --priority "${4:-high}" >/dev/null 2>&1
  log "通知「$1」rc=$?"
}

armed_of(){
  local v
  v=$(sed -n "s/^armed_$1=//p" "$STATE" 2>/dev/null | head -1)
  echo "${v:-1}"
}
set_kv(){
  local f="$STATE.tmp"
  touch "$STATE"
  grep -v "^$1=" "$STATE" > "$f" 2>/dev/null
  echo "$1=$2" >> "$f"
  mv -f "$f" "$STATE"
}

# 温度用 awk 比较（带小数，bash 整数运算不行）
gt(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a>b)}'; }
le(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a<=b)}'; }
ge(){ awk -v a="$1" -v b="$2" 'BEGIN{exit !(a>=b)}'; }

check_once(){
  local temp last t fired_t=""
  temp=$(read_temp)
  [ -z "$temp" ] && { log "读不到温度，跳过"; return 0; }
  last=$(sed -n 's/^last=//p' "$STATE" 2>/dev/null | head -1)
  if [ -z "$last" ]; then
    set_kv last "$temp"
    log "初始化 last=$temp"
    return 0
  fi

  # 重新武装：当前 ≤ 阈值-2
  for t in $THRESH; do
    if [ "$(armed_of "$t")" = "0" ] && le "$temp" "$(awk -v t="$t" -v h="$HYST" 'BEGIN{print t-h}')"; then
      set_kv "armed_$t" 1
      log "重新武装 ${t}℃ (当前 ${temp}℃)"
    fi
  done

  # 从阈值以下升过阈值 + 已武装
  for t in $THRESH; do
    if le "$last" "$t" && gt "$temp" "$t" && [ "$(armed_of "$t")" = "1" ]; then
      fired_t="$t"
    fi
  done

  if [ -n "$fired_t" ]; then
    if [ "$fired_t" = "45" ]; then
      notify "🌡️ 电池 ${temp}℃ 高温" "已超过 45℃ 了，先别充电/停掉重活" "0,400,200,400" "max"
    elif [ "$fired_t" = "44" ]; then
      notify "🌡️ 电池 ${temp}℃ 偏高" "已超过 44℃ 了" "0,300,150,300" "high"
    else
      notify "🌡️ 电池 ${temp}℃" "已超过 42℃" "0,250" "high"
    fi
    for t in $THRESH; do
      [ "$t" = "$fired_t" ] || continue
      set_kv "armed_$t" 0
      # 比这个档更高的档也一起标成已报，免得往下掉时重报
      for t2 in $THRESH; do
        if ge "$t2" "$fired_t"; then set_kv "armed_$t2" 0; fi
      done
    done
  fi

  set_kv last "$temp"
}

case "${1:-}" in
  --once)
    check_once
    ;;
  --test)
    notify "🌡️ 温度报警 测试" "这条是测试消息，看到说明通知栏通了" "0,250" "high"
    ;;
  *)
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
