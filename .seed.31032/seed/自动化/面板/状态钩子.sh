#!/data/data/com.termux/files/usr/bin/bash
# 把「MXY 现在在干什么」写一行 JSON 到 ~/.mxy/状态.json，面板网页读它显示转圈。
# 由 ~/.termux/hooks/ 里的钩子调用，纯 bash，10ms 内返回（钩子预算 3000ms）。
#
#   bash 状态钩子.sh 思考           我开始想了
#   bash 状态钩子.sh 工具 读文件     开始跑某个工具
#   bash 状态钩子.sh 压缩           上下文自动压缩
#   bash 状态钩子.sh 空闲           这轮结束
#   bash 状态钩子.sh 出错           这轮出错
#
# 写成 tmp 再 mv（同目录 rename 是原子的），面板不会读到半个文件。

OUT="$HOME/.mxy/状态.json"
TMP="$OUT.tmp"
NOW=$(date +%s)

case "$1" in
  空闲) printf '{"状态":"空闲","工具":"","时间":%s}\n' "$NOW" > "$TMP" ;;
  出错) printf '{"状态":"出错","工具":"","时间":%s}\n' "$NOW" > "$TMP" ;;
  压缩) printf '{"状态":"压缩","工具":"","时间":%s}\n' "$NOW" > "$TMP" ;;
  工具)
    # 注意：bash 的变量名不能带中文（会静默失效），这里一律用英文名。
    # 工具名里的引号/反斜杠会弄坏 json，剔掉。
    NAME="${2//\"/}"
    NAME="${NAME//\\/}"
    printf '{"状态":"工具","工具":"%s","时间":%s}\n' "$NAME" "$NOW" > "$TMP"
    ;;
  *) printf '{"状态":"思考","工具":"","时间":%s}\n' "$NOW" > "$TMP" ;;
esac

mv -f "$TMP" "$OUT" 2>/dev/null
exit 0
