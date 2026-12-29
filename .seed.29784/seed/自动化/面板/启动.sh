#!/data/data/com.termux/files/usr/bin/bash
# MXY 本地面板 —— 后台起停
#
#   bash 自动化/面板/启动.sh          起（默认 8080）
#   bash 自动化/面板/启动.sh 8081     换个端口起
#   bash 自动化/面板/启动.sh stop     停
#   bash 自动化/面板/启动.sh status   看状态
#
# 日志: ~/.mxy/panel.log

WS=/sdcard/MXY
PIDF=$HOME/.mxy/panel.pid
LOG=$HOME/.mxy/panel.log

mkdir -p "$HOME/.mxy"

case "$1" in
  stop)
    if [ -f "$PIDF" ] && kill "$(cat "$PIDF")" 2>/dev/null; then
      rm -f "$PIDF"; echo "已停止"
    else
      # 中括号是防自杀：pkill 自己命令行里也有这段字，不拆开会把自己也杀掉
      pkill -f '[面]板/panel\.py' 2>/dev/null && echo "已停止" || echo "没在跑"
      rm -f "$PIDF"
    fi
    exit 0
    ;;
  status)
    if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "在跑，pid $(cat "$PIDF")"
      grep -oE 'http://[0-9.]+:[0-9]+' "$LOG" 2>/dev/null | tail -2
    else
      echo "没在跑"
    fi
    exit 0
    ;;
esac

PORT="${1:-8080}"

# 已经在跑就先停
if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
  echo "已经在跑了（pid $(cat "$PIDF")），先 stop"; exit 1
fi

cd "$WS" || exit 1
termux-wake-lock 2>/dev/null

setsid python3 "$WS/自动化/面板/panel.py" "$PORT" > "$LOG" 2>&1 &
echo $! > "$PIDF"

sleep 1.2
if kill -0 "$(cat "$PIDF")" 2>/dev/null; then
  echo "已启动 pid $(cat "$PIDF")"
  cat "$LOG"
else
  echo "启动失败，日志："; cat "$LOG"; rm -f "$PIDF"
fi
