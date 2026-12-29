#!/data/data/com.termux/files/usr/bin/bash
# 副机通知服务（监听 8788，收副机 curl 过来的通知请求 -> 本机通知栏）
#
#   bash 自动化/通知服务/服务.sh start|stop|status
#
# 日志 ~/.mxy/notify-server.log   pid ~/.mxy/notify-server.pid
# token: ~/.mxy/notify-token（副机的 curl 要带 X-Token）
# 保活：自动化/通知服务/拉起.sh（job 6004 / 开机 / 每轮钩子）

S=/sdcard/MXY/自动化/通知服务/notify_server.py
PIDF="$HOME/.mxy/notify-server.pid"
LOG="$HOME/.mxy/notify-server.log"
mkdir -p "$HOME/.mxy"

case "${1:-start}" in
  stop)
    if [ -f "$PIDF" ] && kill "$(cat "$PIDF")" 2>/dev/null; then
      rm -f "$PIDF"; echo "已停止"
    else
      pkill -f '[n]otify_server\.py' 2>/dev/null && echo "已停止" || echo "没在跑"
      rm -f "$PIDF"
    fi
    ;;
  status)
    if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "在跑，pid $(cat "$PIDF")，端口 8788"
    else
      echo "没在跑"
    fi
    ;;
  start)
    if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "已经在跑 pid $(cat "$PIDF")"; exit 0
    fi
    setsid nohup python3 "$S" >> "$LOG" 2>&1 < /dev/null &
    echo $! > "$PIDF"
    sleep 1
    if kill -0 "$(cat "$PIDF")" 2>/dev/null; then
      echo "已启动 pid $(cat "$PIDF")"
    else
      echo "启动失败，看 $LOG"
    fi
    ;;
  *)
    echo "用法: 服务.sh start|stop|status"
    ;;
esac
