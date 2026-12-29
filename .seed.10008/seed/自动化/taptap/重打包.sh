#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# 网页壳 APK 重打包（只换壳，不重抓网页）
#
#   bash 自动化/taptap/重打包.sh <项目名> [--install]
#
#   例：
#   bash 自动化/taptap/重打包.sh 公路之王开车养家
#   bash 自动化/taptap/重打包.sh 公路之王开车养家 --install
#
# 什么时候用：
#   壳模板（自动化/taptap/壳模板/）改过了，想让已经做过的游戏重新打一遍。
#   网页资源不重抓，直接复用 01-源码/<项目名>/assets/www。
#
# 什么时候不用：
#   新游戏 → 用 一键.sh；网页更新了 → 也走 一键.sh（会重抓）。
#
# 产物：04-成品/<项目名>.apk（包名不变，可直接覆盖安装）
# ============================================================
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WS="$(cd "$HERE/../.." && pwd)"

NAME="${1:-}"
INSTALL=0
[ "$2" = "--install" ] && INSTALL=1

[ -n "$NAME" ] || { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }

PROJ="$WS/01-源码/$NAME"
SRC="$PROJ/assets/www"
[ -f "$SRC/index.html" ] || { echo "✗ 没找到 $SRC/index.html"; exit 1; }

# 套壳.sh 会 rm -rf 工程目录，所以先把网页资源搬到临时区
STAGE="$WS/03-临时/rebuild_site"
echo "== 备份网页资源到临时区"
rm -rf "$STAGE"
cp -r "$SRC" "$STAGE"
echo "   $(find "$STAGE" -type f | wc -l) 个文件"

echo "== 用当前壳模板重新打包"
bash "$HERE/套壳.sh" "$STAGE" "$NAME" "" "" 2>&1 | tail -10

APK="$WS/04-成品/$NAME.apk"
[ -f "$APK" ] || { echo "✗ 打包失败"; exit 1; }

echo
echo "== 校验壳里的转屏修复"
JAVA="$PROJ/java/$(echo "com.mxy.web7057695c" >/dev/null; ls "$PROJ/java" | head -1)/"
if grep -q "ShellBridge" "$PROJ"/java/*/*/*/MainActivity.java 2>/dev/null; then
  echo "   ✓ 已含 window.tap 转屏桥"
else
  echo "   ✗ 壳里没有 ShellBridge，检查 壳模板/MainActivity.java"
fi
grep -q 'screenOrientation="fullUser"' "$PROJ/AndroidManifest.xml" \
  && echo "   ✓ 方向为 fullUser（可横可竖）" \
  || echo "   ✗ 方向不是 fullUser"

if [ "$INSTALL" = "1" ]; then
  echo "== 安装到本机"
  echo "   已打开安装器，请在手机上点「安装」：$APK"
  termux-open "$APK" >/dev/null 2>&1 || echo "   打不开安装器，自己去文件管理器点 $APK"
fi

echo
echo "✓ 完成：$APK"
