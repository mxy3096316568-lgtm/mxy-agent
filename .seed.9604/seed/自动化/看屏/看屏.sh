#!/data/data/com.termux/files/usr/bin/bash
# 在独立虚拟屏里启动 App、点一下、截图（不动主屏，但需要主屏亮着）
# 用法: bash 自动化/看屏/看屏.sh <包名> <输出png> [启动后等待ms=5000] [动作...]
# 动作: tap <x> <y>   |   key <keycode，4=返回 3=主页>   |   sleep <ms>
# 例:   bash 自动化/看屏/看屏.sh com.android.settings 03-临时/a.png 5000
#       bash 自动化/看屏/看屏.sh com.android.settings 03-临时/b.png 5000 tap 200 400
set -u
WS=/sdcard/MXY
JAR="$WS/自动化/看屏/vdtool.jar"
PKG="${1:?用法: 看屏.sh <包名> <输出png> [等待ms] [动作...]}"
OUT="${2:?缺输出 png 路径}"
WAITMS="${3:-5000}"
shift $(( $# < 3 ? $# : 3 ))
if [ "$#" -lt 1 ]; then WAITMS=5000; fi
case "$OUT" in /*) ;; *) OUT="$WS/$OUT" ;; esac

# 主屏熄着虚拟屏不出帧，先点亮（会亮一下用户屏幕）
STATE=$(su -c "dumpsys power" 2>/dev/null | grep -m1 'mWakefulness=' || true)
case "$STATE" in
  *Awake*) ;;
  *) echo "[看屏] 主屏熄着，点亮一下"
     su -c "input keyevent 224" >/dev/null 2>&1
     sleep 2 ;;
esac

su -c "CLASSPATH=$JAR app_process /system/bin VdTool $PKG $OUT $WAITMS $*"
