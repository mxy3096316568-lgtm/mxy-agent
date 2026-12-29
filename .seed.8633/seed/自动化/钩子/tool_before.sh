#!/data/data/com.termux/files/usr/bin/bash
# MXY 内核事件钩子：tool_before.sh
# 纯 bash 写一行日志，不起 python —— 快（约 8ms），且绝不阻塞。
LOG=/sdcard/MXY/03-临时/通知.log

# 静音开关：建这个文件就不记工具日志
[ -e "$HOME/.mxy/.quiet-tools" ] && exit 0

{
  case "tool_before" in
    tool_before) printf "[%s] 工具前：%s\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TOOL_NAME:-?}" ;;
    tool_after)  printf "[%s] 工具后：%s\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TOOL_NAME:-?}" ;;
    compress)    printf "[%s] 上下文已自动压缩（第 %s 轮，占用 %s%%）\n" "$(date '+%Y-%m-%d %H:%M:%S')" "${MXY_TURN:-?}" "${MXY_CTX_PCT:-?}" ;;
  esac
} >> "$LOG" 2>/dev/null

# ── 上下文用量提醒 ────────────────────────────
# 成本跟缓存命中率强相关：命中 99% 时一次请求约 1 积分，
# 命中 0% 时约 35 积分。上下文越大，缓存失效一次越贵。
# 到 80% 提醒一次（别刷屏），到 90% 每次提醒。
PCT=${MXY_CTX_PCT:-0}
FLAG=/sdcard/MXY/03-临时/.上下文提醒

if [ "$PCT" -ge 90 ] 2>/dev/null; then
  timeout 1 termux-notification -t "上下文 ${PCT}%" \
    -c "快到归档线了。归档=缓存重建，上下文越大越贵。长任务考虑开新会话。" \
    -i "mxy-alert" >/dev/null 2>&1
elif [ "$PCT" -ge 80 ] 2>/dev/null; then
  if [ ! -f "$FLAG" ]; then
    timeout 1 termux-notification -t "上下文 ${PCT}%" \
      -c "已到 ${PCT}%，还有余量。再涨就要归档了。" \
      -i "mxy-alert" >/dev/null 2>&1
    : > "$FLAG"
  fi
elif [ "$PCT" -lt 70 ] 2>/dev/null; then
  rm -f "$FLAG" 2>/dev/null
fi

exit 0