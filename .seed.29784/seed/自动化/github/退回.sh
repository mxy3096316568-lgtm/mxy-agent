#!/data/data/com.termux/files/usr/bin/bash
# 退回内核到某个版本（先看 tag 列表，再选一个）
# 用法：bash 自动化/github/退回.sh list        看所有版本
#       bash 自动化/github/退回.sh 8.4.47      回退到该版本（工作区文件会被改回旧版）
#       bash 自动化/github/退回.sh 8.4.47 临时  只切到临时分支，不覆盖当前文件
set -u

G=$HOME/.mxy-pub/pub
W=$HOME/src834/mxy-src
GK="git --git-dir=$G --work-tree=$W"
A="${1:-list}"
B="${2:-}"

if [ "$A" = "list" ]; then
  $GK tag --sort=-v:refname | head -20
  echo
  $GK log --oneline | head -10
  exit 0
fi

if ! $GK rev-parse -q --verify "refs/tags/$A" >/dev/null; then
  echo "✗ 没有这个版本：$A" >&2
  echo "现有版本：" >&2
  $GK tag --sort=-v:refname | head -20 >&2
  exit 1
fi

if [ -n "$B" ]; then
  $GK checkout -q -b "$B" "$A" 2>&1 | tail -2
  echo "已切到分支 $B（$A）"
else
  echo "注意：会把 $W 的文件改回 $A"
  $GK checkout -q "$A" -- . 2>&1 | tail -2
  echo "已回退到 $A；改完要重新发布时用 推送.sh"
fi
