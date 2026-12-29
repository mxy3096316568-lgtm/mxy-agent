#!/bin/bash
# 装安卓打包工具链（devkit v2.18）到 ~/dk
# 用法：bash 自动化/java打包/装devkit.sh
#
# 来源优先级：
#   1) 环境变量 DK_SRC 指定的目录
#   2) 04-成品/纯Java安卓模板-离线包-*.zip（推荐，解压 devkit/ 出来）
#   3) ~/dk 已装好则直接跳过
#
# 说明：/sdcard 是 noexec，工具必须先复制到 home 才能跑。
#       devkit 自带 JDK 只能在 glibc 环境跑，这里软链到 Termux 的 openjdk-21。
#       容器里用的话：cp -r ~/dk /rootfs/opt/dk，然后用 /opt/dk/jdk 里的原版 JDK。
set -e

WS="$(cd "$(dirname "$0")/../.." && pwd)"
DST=$HOME/dk
TERMUX_JDK=$PREFIX/lib/jvm/java-21-openjdk

if ! command -v javac >/dev/null; then echo "先 pkg install openjdk-21" >&2; exit 1; fi

# 已装好就跳过
if [ -x "$DST/tools/aapt2" ] && [ -f "$DST/libs/android.jar" ] && [ -x "$DST/jdk/jdk-21.0.13+9/bin/javac" ]; then
  echo "已装好：$DST（要重装加 --force）"
  [ "${1:-}" = "--force" ] || exit 0
fi

echo "== 准备 devkit 源 =="
TMP=""
cleanup() { [ -n "$TMP" ] && rm -rf "$TMP"; }
trap cleanup EXIT

SRC="$DK_SRC"
if [ -z "$SRC" ]; then
  ZIP="$(ls -1t "$WS"/02-文档/纯Java安卓模板-离线包-*.zip "$WS"/04-成品/纯Java安卓模板-离线包-*.zip 2>/dev/null | head -1)"
  if [ -n "$ZIP" ]; then
    echo "  从离线包解出：$ZIP"
    TMP="$(mktemp -d)"
    unzip -q "$ZIP" "*/devkit/*" -d "$TMP" || { echo "解压失败" >&2; exit 1; }
    SRC="$(find "$TMP" -maxdepth 3 -type d -name devkit | head -1)"
  fi
fi
if [ ! -d "$SRC" ]; then
  echo "找不到 devkit。可用方式：" >&2
  echo "  DK_SRC=/path/to/devkit bash $0" >&2
  echo "  或把 纯Java安卓模板-离线包-*.zip 放到 04-成品/" >&2
  exit 1
fi
echo "  源：$SRC"

echo "== 复制到 $DST =="
rm -rf "$DST"
mkdir -p "$DST"
cp -r "$SRC"/. "$DST"/

echo "== 换成 Termux JDK =="
rm -rf "$DST/jdk"
mkdir -p "$DST/jdk"
ln -s "$TERMUX_JDK" "$DST/jdk/jdk-21.0.13+9"

echo "== 加执行位 =="
chmod -R +x "$DST/tools" "$DST/scripts" 2>/dev/null || true
chmod +x "$DST"/scripts/*.sh 2>/dev/null || true

echo "== 自检 =="
"$DST/jdk/jdk-21.0.13+9/bin/javac" -version
"$DST/tools/aapt2" version | head -1
echo "OK: $DST 可用"
echo "推荐用模板打包：cd 01-源码/纯Java安卓模板 && bash build_apk.sh <工程目录> <输出名>"
