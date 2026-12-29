#!/data/data/com.termux/files/usr/bin/bash
# 内核源码自动备份：源码有变化就打包一份，保留最近 12 份
# 用法：bash 自动化/内核备份/备份.sh
# 由 ~/.termux/hooks/tool_before.sh 在工具参数提到内核目录时自动调用
SRC="$HOME/src834/mxy-src"
DEST="$HOME/src834/备份-auto"
HASHFILE="$HOME/.mxy/kernel-src.md5"

cd "$SRC" || exit 0
[ -d src ] || exit 0

NOW=$(find src test Makefile build.sh -type f -exec md5sum {} + 2>/dev/null | sort -k2 | md5sum | cut -d' ' -f1)
OLD=$(cat "$HASHFILE" 2>/dev/null)
[ "$NOW" = "$OLD" ] && exit 0

mkdir -p "$DEST"
STAMP=$(date '+%m%d-%H%M%S')
tar czf "$DEST/kernel-$STAMP.tar.gz" src test Makefile build.sh || exit 0
printf '%s\n' "$NOW" > "$HASHFILE"

# 只留最近 12 份
ls -1t "$DEST"/kernel-*.tar.gz 2>/dev/null | tail -n +13 | while read -r f; do rm -f "$f"; done
exit 0
