#!/data/data/com.termux/files/usr/bin/bash
# 关掉常驻虚拟屏会话（释放虚拟屏，App 随之退出）
set -u
WS=/sdcard/MXY
DIR="$WS/03-临时/看屏"
if [ ! -s "$DIR/pid.txt" ]; then
  echo "[看屏] 没开着"
  rm -f "$DIR/cmd" "$DIR/out.txt"
  exit 0
fi
printf 'quit' > "$DIR/cmd"
for i in $(seq 1 40); do
  [ -s "$DIR/pid.txt" ] || break
  sleep 0.5
done
if [ -s "$DIR/pid.txt" ]; then
  PID=$(cat "$DIR/pid.txt")
  echo "[看屏] serve 没自己退，kill $PID"
  su -c "kill $PID" >/dev/null 2>&1
  rm -f "$DIR/pid.txt"
fi
rm -f "$DIR/cmd" "$DIR/out.txt"
echo "[看屏] 关了"
