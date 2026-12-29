#!/data/data/com.termux/files/usr/bin/bash
# 回复完成：记账 + 通知 + 震动 + 交接文档大小检查
# 顺序要紧：记账必须在通知之前 —— 通知要显示今日花费，
# 用上一轮的旧数字会滞后一轮，看着像没更新。
# 记账约 120ms，通知超时 2.6s，加起来仍在 3000ms 预算内。
# 每个都用 timeout 包住，任何一个卡住都不至于拖死整轮。
# 整个脚本必须在 3000ms 内返回，内核会强杀超时的钩子。

# 记账：只重算今天，读 usage.log 全量重算，幂等。
timeout 1.2 python3 /sdcard/MXY/自动化/用量日志/记账.py --today >/dev/null 2>&1

timeout 2.6 bash /sdcard/MXY/自动化/通知/mxy_notify.sh turn_end

# ── 交接文档大小检查 ──────────────────────────
# 内核注入交接文档时会按 HANDOFF_MAX_BYTES（默认 12000）截断，
# 超出的部分模型根本看不到，而且不会报错。这里主动盯着。
#
# 用 bash 内建 $(<file) 而不是 wc，省一次进程启动；
# 但字节数得靠 ${#var}——那是字符数不是字节数，中文会少算。
# 所以还是用 stat，它够快（微秒级）。
HANDOFF=/sdcard/MXY/05-交接/AGENTS.md
LIMIT=12000          # 与 config.txt 的 HANDOFF_MAX_BYTES 保持一致
WARN=9600            # 80%，提前预警

if [ -f "$HANDOFF" ]; then
  SIZE=$(stat -c %s "$HANDOFF" 2>/dev/null || echo 0)
  if [ "$SIZE" -gt "$LIMIT" ]; then
    # 已经超了：每次回复都提醒，直到压下来
    OVER=$((SIZE - LIMIT))
    timeout 1 termux-notification -t "⚠ 交接文档超限" \
      -c "现在 ${SIZE} 字节，超 ${OVER} 字节。尾部内容不会进上下文，该压一压了。" \
      -i "mxy-alert" >/dev/null 2>&1
  elif [ "$SIZE" -gt "$WARN" ]; then
    # 到 80% 只提醒一次，别刷屏
    FLAG=/sdcard/MXY/03-临时/.交接接近上限
    if [ ! -f "$FLAG" ]; then
      PCT=$((SIZE * 100 / LIMIT))
      timeout 1 termux-notification -t "交接文档快满了" \
        -c "现在 ${SIZE} 字节（${PCT}%），上限 ${LIMIT}。超过后尾部会被截掉。" \
        -i "mxy-alert" >/dev/null 2>&1
      : > "$FLAG"
    fi
  else
    # 回到安全区，清掉提醒标记，下次接近时还能再提醒一次
    rm -f /sdcard/MXY/03-临时/.交接接近上限 2>/dev/null
  fi
fi

exit 0
