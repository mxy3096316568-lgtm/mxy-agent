#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# 网页游戏套壳成 APK
#
#   bash 自动化/taptap/套壳.sh <站点目录> <应用名> [包名]
#   bash 自动化/taptap/套壳.sh 03-临时/site 我的游戏
#   bash 自动化/taptap/套壳.sh 03-临时/site 我的游戏 com.mxy.mygame
#
# <站点目录>：crawl.py 抓下来的目录，里面要有 index.html
# 产物：04-成品/<应用名>.apk
#
# 原理：内置本地 WebView 壳，用 https://appassets.mxy.local/ 假域名
#       在 shouldInterceptRequest 里从 assets 返回文件，
#       这样 ES module（Vite 打包的）才能正常加载，全程不联网。
# ============================================================
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WS="$(cd "$HERE/../.." && pwd)"
TPL="$WS/01-源码/纯Java安卓模板"

SITE="${1:-}"
NAME="${2:-}"
PKG="${3:-}"
CHEAT="${4:-}"   # 可选：作弊脚本路径，会被拷成 assets/www/.cheat.js

[ -n "$SITE" ] && [ -n "$NAME" ] || { sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
[ -f "$SITE/index.html" ] || { echo "✗ $SITE 里没有 index.html"; exit 1; }

# 包名：默认按应用名生成（只留字母数字）
if [ -z "$PKG" ]; then
  slug=$(printf '%s' "$NAME" | md5sum | cut -c1-8)
  PKG="com.mxy.web$slug"
fi
PROJ="$WS/01-源码/$NAME"

echo "== 建工程 $PROJ"
rm -rf "$PROJ"
mkdir -p "$PROJ/java/com/$(echo "$PKG" | cut -d. -f2)/$(echo "$PKG" | cut -d. -f3)" \
         "$PROJ/res/values" "$PROJ/art" "$PROJ/out"

JAVA_DIR="$PROJ/java/$(echo "$PKG" | tr '.' '/')"
mkdir -p "$JAVA_DIR"

# 1. Java 壳（只换 package 行）
sed "1s/^package .*/package $PKG;/" "$HERE/壳模板/MainActivity.java" > "$JAVA_DIR/MainActivity.java"

# 2. Manifest
sed "s/package=\"com\.mxy\.zhu\"/package=\"$PKG\"/" "$HERE/壳模板/AndroidManifest.xml" > "$PROJ/AndroidManifest.xml"

# 3. 字符串
cat > "$PROJ/res/values/strings.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<resources>
    <string name="app_name">$NAME</string>
</resources>
EOF

# 4. 图标：站点自带的 favicon 优先，否则用通用竹叶图标
ICON="$HERE/壳模板/ic_launcher.svg"
[ -f "$ICON" ] || cp "$WS/01-源码/纯Java安卓模板/samples/hello/art/ic_launcher.svg" "$ICON"
cp "$ICON" "$PROJ/art/ic_launcher.svg"

# 5. 打包参数
printf 'minSdk=24\ntargetSdk=34\n' > "$PROJ/app.conf"

# 6. 网页资源
echo "== 拷网页资源"
mkdir -p "$PROJ/assets"
cp -r "$SITE" "$PROJ/assets/www"
# 作弊脚本（可选）：第 4 个参数，或站点目录里已自带 .cheat.js
if [ -n "$CHEAT" ]; then
  cp "$CHEAT" "$PROJ/assets/www/.cheat.js"
fi
if [ -f "$PROJ/assets/www/.cheat.js" ]; then
  echo "   作弊按钮：$(sed -n '1s/^\/\/@label \{0,1\}//p' "$PROJ/assets/www/.cheat.js")"
fi
echo "   $(find "$PROJ/assets/www" -type f | wc -l) 个文件，$(du -sk "$PROJ/assets/www" | cut -f1) KB"

# 7. 编译
echo "== 打包"
cd "$TPL"
bash build_apk.sh "$PROJ" "$NAME" --no-rules 2>&1 | tail -8

APK="$PROJ/out/$NAME.apk"
if [ -f "$APK" ]; then
  mkdir -p "$WS/04-成品"
  cp "$APK" "$WS/04-成品/$NAME.apk"
  echo
  echo "✓ 成品：04-成品/$NAME.apk  ($(du -k "$WS/04-成品/$NAME.apk" | cut -f1) KB)"
  echo "  安装：在文件管理器里点它；或者"
  echo "  termux-open /sdcard/MXY/04-成品/$NAME.apk   （调起系统安装器，自己点安装）"
else
  echo "✗ 打包失败"; exit 1
fi
