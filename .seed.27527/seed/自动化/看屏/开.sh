#!/data/data/com.termux/files/usr/bin/bash
# 开一个常驻虚拟屏会话（独立虚拟屏里拉 App，不动主屏）
# 用法: bash 自动化/看屏/开.sh <包名>
# 例:   bash 自动化/看屏/开.sh com.netease.cloudmusic
# 开了之后用 命令.sh 发指令，用完 关.sh 关掉
set -u
WS=/sdcard/MXY
JAR="$WS/自动化/看屏/vdtool.jar"
DIR="$WS/03-临时/看屏"
PKG="${1:?用法: 开.sh <包名>}"

if [ -s "$DIR/pid.txt" ]; then
  echo "[看屏] 已经开着了 pid=$(cat "$DIR/pid.txt")，先 关.sh"
  exit 1
fi

# 主屏熄着虚拟屏不出帧，先点亮
STATE=$(su -c "dumpsys power" 2>/dev/null | grep -m1 'mWakefulness=' || true)
case "$STATE" in
  *Awake*) ;;
  *) echo "[看屏] 主屏熄着，点亮一下"
     su -c "input keyevent 224" >/dev/null 2>&1
     sleep 2 ;;
esac

mkdir -p "$DIR"
rm -f "$DIR/pid.txt" "$DIR/cmd" "$DIR/out.txt"
setsid nohup su -c "CLASSPATH=$JAR app_process /system/bin VdTool serve $DIR $PKG" \
  > "$DIR/su.log" 2>&1 &
for i in $(seq 1 60); do
  [ -s "$DIR/pid.txt" ] && break
  sleep 0.5
done
if [ -s "$DIR/pid.txt" ]; then
  echo "[看屏] 好了 pid=$(cat "$DIR/pid.txt")  包=$PKG"
else
  echo "[看屏] 起不来，看 $DIR/log.txt"
  tail -5 "$DIR/log.txt" 2>/dev/null
  exit 1
fi
