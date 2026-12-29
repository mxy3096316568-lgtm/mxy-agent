#!/usr/bin/env bash
# 只读 Scout：让 mxy -p 在只读模式里跑一趟小调研，只把摘要交回主会话。
#
# 用法：
#   bash 自动化/scout/scout.sh "调查 03-临时 里哪些能删"
#   bash 自动化/scout/scout.sh "看看 xxx 工程用什么打包" 8
#
# 参数：$1 目标（必填）；$2 轮次上限（默认 8）
# 产物：原文落 03-临时/scout/<时间>-<hash>.md，主会话只拿摘要 + 路径。
#
# 为什么用它：主会话里塞一堆原始日志既贵又会冲掉缓存。丢给子进程跑，
# 子进程死了不影响主会话；子进程里 MXY_READONLY=1，写类工具根本不给。

set -u

WS="${WS:-/sdcard/MXY}"
GOAL="${1:-}"
TURNS="${2:-8}"

if [ -z "$GOAL" ]; then
  echo "用法：bash 自动化/scout/scout.sh \"要调研什么\" [轮次]"
  exit 2
fi

# 防递归：已经在 Scout 里就不许再套一层
if [ -n "${MXY_READONLY:-}" ]; then
  echo "scout: 检测到 MXY_READONLY，已在只读子进程里，拒绝递归"
  exit 3
fi

MXY_BIN="${MXY_BIN:-$HOME/.local/bin/mxy}"
[ -x "$MXY_BIN" ] || MXY_BIN="$HOME/src834/mxy-src/mxy"
if [ ! -x "$MXY_BIN" ]; then
  echo "scout: 找不到 mxy 可执行文件（试过 ~/.local/bin/mxy 和源码树）"
  exit 4
fi

OUTDIR="$WS/03-临时/scout"
mkdir -p "$OUTDIR"
STAMP="$(date +%Y%m%d-%H%M%S)"
HASH="$(printf '%s' "$GOAL" | md5sum | cut -c1-8)"
RAW="$OUTDIR/$STAMP-$HASH.md"

PROMPT="只读调研下面这个目标，查完就停。
严禁改文件、严禁打包、严禁安装、严禁动真机。
用最少的命令查清，一条命令能查完的不要拆成三条。
只输出结论：① 现状（关键文件带路径和行号）② 3~5 步建议 ③ 你确认不了的地方直说「查不到」。
目标：$GOAL"

# 独立会话目录，不污染主会话历史；钩子关掉避免套娃
export MXY_READONLY=1
export MXY_HOOKS=0

# 轮次上限：内核没有 --max-turns 参数（src/main.c 的参数表里没这个），
# 只能复制一份临时 config，把 MAX_TURNS 改小，用 MXY_CONFIG 指过去。
BASE_CFG="${MXY_CONFIG:-$WS/配置/config.txt}"
TMP_CFG="$(mktemp "$OUTDIR/.scout-config.XXXXXX")"
sed "s/^MAX_TURNS *=.*/MAX_TURNS = $TURNS/" "$BASE_CFG" >"$TMP_CFG"
export MXY_CONFIG="$TMP_CFG"

"$MXY_BIN" -p "$PROMPT" >"$RAW" 2>&1
RC=$?
rm -f "$TMP_CFG"

BYTES=$(wc -c <"$RAW" | tr -d ' ')
echo "── scout 完成（rc=$RC，${BYTES}B）"
echo "原文：$RAW"
echo "── 摘要（前 40 行）"
head -40 "$RAW"
exit $RC
