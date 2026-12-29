#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# TapTap 网页游戏 → 独立 APK（一条命令全流程）
#
#   bash 自动化/taptap/一键.sh <appId 或 TapTap 链接> [应用名] [选项]
#
#   例：
#   bash 自动化/taptap/一键.sh 1083767
#   bash 自动化/taptap/一键.sh https://lite.taptap.cn/game-detail/1083767
#   bash 自动化/taptap/一键.sh 1083767 砍竹子模拟器
#   bash 自动化/taptap/一键.sh 1083767 砍竹子模拟器 --install   # 顺便装上
#
# 选项：
#   --install    打包完调起系统安装器（自己点「安装」，不用 root）
#   --name 名字  等价于第 2 个参数
#   --cache 目录 缓存目录（默认从 TapTap 极速版读，/data/data 读不到就自己拷）
#
# 前提：这个游戏在 TapTap 极速版里打开过至少一次（否则缓存里没地址）
#
# 产物：04-成品/<应用名>.apk
# ============================================================
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
WS="$(cd "$HERE/../.." && pwd)"
TMP="$WS/03-临时/ttbuild"

APPID=""; NAME=""; CACHE=""; INSTALL=0; FORCE_URL=""; CHEAT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --install) INSTALL=1; shift ;;
    --name)    NAME="$2"; shift 2 ;;
    --cache)   CACHE="$2"; shift 2 ;;
    --url)     FORCE_URL="$2"; shift 2 ;;
    --cheat)   CHEAT="$2"; shift 2 ;;
    -h|--help) sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *)
      # 纯数字或 taptap 链接 → appId；其它 → 应用名
      case "$1" in
        *[!0-9]*) if [ -z "$NAME" ]; then NAME="$1"; else :; fi ;;
        *)        if [ -z "$APPID" ]; then APPID="$1"; elif [ -z "$NAME" ]; then NAME="$1"; fi ;;
      esac
      shift ;;
  esac
done
if [ -z "$APPID" ] && [ -z "$FORCE_URL" ]; then
  sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 1
fi

mkdir -p "$TMP"

# ---------- 1. 找入口地址 ----------
echo "== 1/4 定位游戏资源地址"
if [ -n "$FORCE_URL" ]; then
  ENTRY="$FORCE_URL"
  echo "   用 --url 指定的地址"
else
# Termux 自己读不了 /data/data，先用权限闸门把缓存捞出来
if [ -z "$CACHE" ]; then
  echo "   从 TapTap 极速版捞 WebView 缓存…"
  # 不用 root：/data/data 读不了，多半会失败 —— 失败就提示先自己拷
  rm -rf "$TMP/Cache_Data" 2>/dev/null
  cp -r "/data/data/com.taptap.lite/cache/webview_h5_game/Default/HTTP Cache/Cache_Data" "$TMP/" 2>/dev/null
  if [ -d "$TMP/Cache_Data" ]; then
    chmod -R u+rwX "$TMP/Cache_Data" 2>/dev/null; du -sk "$TMP/Cache_Data"
  else
    echo "   ✗ 读不到 TapTap 缓存（/data/data 要 root）。先自己把 Cache_Data 拷到 $TMP/ 再用 --cache 指定"
  fi
  [ -d "$TMP/Cache_Data" ] && CACHE="$TMP/Cache_Data"
fi

ENTRY=$(python3 "$HERE/找地址.py" "$APPID" ${CACHE:+--cache "$CACHE"} 2>&1 | tee "$TMP/找地址.log" | grep -oE 'https://[^ ]+/index\.html' | head -1)
if [ -z "$ENTRY" ]; then
  echo "✗ 没找到资源地址，详情："
  tail -20 "$TMP/找地址.log"
  exit 1
fi
echo "   $ENTRY"
fi

# ---------- 2. 抓整站 ----------
echo "== 2/4 下载网页资源"
rm -rf "$TMP/site"
python3 "$HERE/crawl.py" "$ENTRY" "$TMP/site" 2>&1 | tail -4

[ -f "$TMP/site/index.html" ] || { echo "✗ 抓取失败，没有 index.html"; exit 1; }

# ---------- 3. 应用名 ----------
if [ -z "$NAME" ]; then
  NAME=$(python3 "$HERE/找地址.py" "$APPID" ${CACHE:+--cache "$CACHE"} 2>/dev/null | grep -m1 '游戏名 =' | sed 's/.*= *//')
fi
[ -n "$NAME" ] || NAME="游戏$APPID"
echo "== 3/4 应用名：$NAME"

# ---------- 4. 套壳打包 ----------
echo "== 4/4 打包 APK"
bash "$HERE/套壳.sh" "$TMP/site" "$NAME" "" "$CHEAT" 2>&1 | tail -8

APK="$WS/04-成品/$NAME.apk"
[ -f "$APK" ] || { echo "✗ 打包失败"; exit 1; }

# ---------- 可选：装机 ----------
if [ "$INSTALL" = "1" ]; then
  echo "== 安装到本机"
  # 装 APK 要 root，现在不用 root：打开系统安装器，用户自己点「安装」
  echo "   已打开安装器，请在手机上点「安装」：$APK"
  termux-open "$APK" >/dev/null 2>&1 || echo "   打不开安装器，自己去文件管理器点 $APK"
fi

echo
echo "✓ 完成：$APK"
