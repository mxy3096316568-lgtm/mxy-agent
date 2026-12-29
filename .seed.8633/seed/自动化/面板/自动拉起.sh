#!/data/data/com.termux/files/usr/bin/bash
# 面板存活检查：没跑就拉起，跑着就什么都不做。
#
#   bash ~/.local/bin/panel-up.sh          静默检查（给钩子/开机用）
#   bash ~/.local/bin/panel-up.sh -v       说一句结果
#
# 谁调用：~/.termux/hooks/turn_start.sh（每轮 MXY 开始时）、
#         自动化/开机/boot-tasks.sh（开机时）。
# 硬要求：3 秒内返回。所以只做「读 pid / kill -0 / setsid 丢后台」，不等它起来。
#
# 为什么不用 pkill 判断：pkill 自己的命令行就含匹配串，会把自己杀掉。

set -u

WS=/sdcard/MXY
PIDF="$HOME/.mxy/panel.pid"
LOG="$HOME/.mxy/panel.log"
PORT=8080
QUIET=1
[ "${1:-}" = "-v" ] && QUIET=0

say() { [ "$QUIET" = 0 ] && echo "$*"; return 0; }

mkdir -p "$HOME/.mxy"

# 已经在跑
if [ -f "$PIDF" ]; then
  P=$(cat "$PIDF" 2>/dev/null)
  if [ -n "${P:-}" ] && kill -0 "$P" 2>/dev/null; then
    say "在跑，pid $P"
    exit 0
  fi
fi

# pid 文件失效：先看看是不是换了地方跑（pid 文件丢过的情况）
# 用 [p] 断开字符集，避免 pkill 匹配到自己
if pgrep -f '[面]板/panel\.py' >/dev/null 2>&1; then
  pgrep -f '[面]板/panel\.py' | head -1 > "$PIDF"
  say "已在跑（补齐 pid 文件）"
  exit 0
fi

cd "$WS" || exit 1
termux-wake-lock 2>/dev/null
setsid python3 "$WS/自动化/面板/panel.py" "$PORT" >> "$LOG" 2>&1 &
echo $! > "$PIDF"
say "已拉起 pid $(cat "$PIDF")"
exit 0
