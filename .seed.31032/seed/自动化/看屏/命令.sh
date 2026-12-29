#!/data/data/com.termux/files/usr/bin/bash
# 给常驻虚拟屏发一条指令，等它回话
# 用法: bash 自动化/看屏/命令.sh <指令...>
# 走 su 常驻会话，实测 dump≈0.55s / shot≈0.18s / tap≈0.25s（比 uiautomator dump 3s 快 5 倍）
# 指令: dump [路径]   → 写节点表(文本+中心坐标)
#       shot [路径]   → 截图 png
#       tap x y       | key <keycode> | sleep <ms>
# 例:   bash 自动化/看屏/命令.sh dump 03-临时/树.txt
#       bash 自动化/看屏/命令.sh tap 360 800
set -u
WS=/sdcard/MXY
DIR="$WS/03-临时/看屏"
[ -s "$DIR/pid.txt" ] || { echo "[看屏] 没开会话，先 开.sh"; exit 1; }
CMD="$*"
# 路径补全成绝对路径
set -- $CMD
NEW="$1"
shift
for a in "$@"; do
  case "$a" in
    /*) NEW="$NEW $a" ;;
    ''|*[!0-9]*) NEW="$NEW $WS/$a" ;;
    *) NEW="$NEW $a" ;;
  esac
done
rm -f "$DIR/out.txt"
printf '%s' "$NEW" > "$DIR/cmd"
for i in $(seq 1 900); do
  [ -f "$DIR/out.txt" ] && break
  sleep 0.05
done
if [ -f "$DIR/out.txt" ]; then head -1 "$DIR/out.txt"; else echo "[看屏] 超时没回话"; tail -3 "$DIR/log.txt"; fi
