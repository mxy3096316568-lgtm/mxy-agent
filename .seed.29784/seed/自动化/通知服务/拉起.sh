#!/data/data/com.termux/files/usr/bin/bash
# 通知服务保活：没在跑就后台拉起（job 6004 每 15 分钟 / 开机 / 每轮钩子）
# 用法：bash 自动化/通知服务/拉起.sh [-v]
set -u
S=/sdcard/MXY/自动化/通知服务/服务.sh
PIDF="$HOME/.mxy/notify-server.pid"
QUIET=1
[ "${1:-}" = "-v" ] && QUIET=0
say(){ [ "$QUIET" = 0 ] && echo "$*"; return 0; }

if [ -f "$PIDF" ]; then
  P=$(cat "$PIDF" 2>/dev/null)
  if [ -n "${P:-}" ] && kill -0 "$P" 2>/dev/null; then
    say "在跑，pid $P"; exit 0
  fi
fi
bash "$S" start >/dev/null 2>&1
say "已拉起 pid=$(cat "$PIDF" 2>/dev/null)"
