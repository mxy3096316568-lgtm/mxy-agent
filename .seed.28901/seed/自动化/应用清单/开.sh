#!/data/data/com.termux/files/usr/bin/bash
# 打开应用：按名字模糊查清单并直接 am start
# 用法：bash 自动化/应用清单/开.sh 网易云
# 命中多个就列出来不打开；加 -f 用第一个命中
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
TSV="$HERE/清单.tsv"
FORCE=0
if [ "${1:-}" = "-f" ]; then FORCE=1; shift; fi
KW="${1:-}"
if [ -z "$KW" ]; then echo "用法：bash 自动化/应用清单/开.sh <应用名关键词>"; exit 1; fi
[ -f "$TSV" ] || { echo "没有清单，先跑 python3 $HERE/生成.py"; exit 1; }

# 匹配：名称包含关键词（不分大小写）或包名包含关键词
HITS=$(awk -F'\t' -v kw="$KW" '
  BEGIN { k = tolower(kw) }
  {
    name = tolower($2); pkg = tolower($1)
    if (index(name, k) > 0 || index(pkg, k) > 0) print $0
  }' "$TSV")

N=$(printf '%s' "$HITS" | grep -c . || true)
if [ "$N" = "0" ]; then
  echo "没找到「$KW」。输入 python3 $HERE/生成.py $KW 可以模糊查"
  exit 1
fi

if [ "$N" -gt 1 ] && [ "$FORCE" = "0" ]; then
  echo "「$KW」命中 $N 个，选一个或换个词（或加 -f 用第一个）："
  printf '%s\n' "$HITS" | awk -F'\t' '{ printf "  %s\t%s\t%s\n", $2, $1, $3 }'
  exit 0
fi

LINE=$(printf '%s\n' "$HITS" | head -1)
PKG=$(printf '%s' "$LINE" | cut -f1)
NAME=$(printf '%s' "$LINE" | cut -f2)
ACT=$(printf '%s' "$LINE" | cut -f3)

if [ -z "$ACT" ]; then
  echo "「$NAME」($PKG) 没有启动界面（清单里 Activity 为空）"
  exit 1
fi
am start -n "$PKG/$ACT" >/dev/null 2>&1 || am start -n "$PKG/$ACT"
echo "已打开「$NAME」($PKG/$ACT)"
