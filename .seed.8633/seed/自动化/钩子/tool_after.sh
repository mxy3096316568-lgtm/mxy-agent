#!/data/data/com.termux/files/usr/bin/bash
# MXY 内核事件钩子：tool_after.sh
# 纯 bash 写一行日志，不起 python —— 快（约 8ms），且绝不阻塞。
LOG=/sdcard/MXY/03-临时/通知.log

# 静音开关：建这个文件就不记工具日志
[ -e "$HOME/.mxy/.quiet-tools" ] && exit 0

{
  case "tool_after" in
    tool_before) printf "[%s] 工具前：%s\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TOOL_NAME:-?}" ;;
    tool_after)  printf "[%s] 工具后：%s\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TOOL_NAME:-?}" ;;
    compress)    printf "[%s] 上下文已自动压缩（第 %s 轮）\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TURN:-?}" ;;
  esac
} >> "$LOG" 2>/dev/null

exit 0
