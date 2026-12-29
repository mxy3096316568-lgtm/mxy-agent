#!/data/data/com.termux/files/usr/bin/bash
# MXY 通知（只管通知，不自动补发）
# 用法：mxy_notify.sh turn_end | turn_error
# 同一通道 mxy：完成=短震一下，出错=短震两下
# 试运行（不发通知）：MXY_NOTIFY_DRY=1 bash mxy_notify.sh turn_end

EVENT=${1:-${MXY_EVENT:-}}
TURN=${MXY_TURN:-0}
LOG=/sdcard/MXY/03-临时/通知.log
DRY=${MXY_NOTIFY_DRY:-0}

log() { printf '[%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >> "$LOG" 2>/dev/null; }

# 回复摘要：第一行像样的文字，截 60 字
get_summary() {
  local t
  t=$(head -30 "$MXY_REPLY_FILE" 2>/dev/null)
  [ -z "$t" ] && t="${MXY_REPLY:-}"
  printf '%s\n' "$t" | grep -vE '^[[:space:]]*(```|#|>|---|===|\|)' \
    | grep -vE '^[[:space:]]*$' | head -1 | cut -c1-60
}

# 今日花费：直接读记账脚本写的日结文件，避免重复算一遍。
# 文件不存在（今天还没用量）就返回空，通知里不显示这一行。
get_cost() {
  local f="/sdcard/MXY/Token/$(date +%F).txt" v
  [ -f "$f" ] || return 0
  v=$(grep -m1 '^折合金额:' "$f" 2>/dev/null | sed 's/^折合金额: *//; s/ *元$//')
  [ -n "$v" ] && printf '今日 %.2f 元' "$v"
}

notify() { # $1 标题 $2 正文 $3 震动pattern $4 震动毫秒(0=不单独震)
  if [ "$DRY" = 1 ]; then echo "[DRY] 通知：$1 / $2 / 震 $3 ${4}ms"; return 0; fi
  # --sound 不能省：通道 mxy 建好后，通知上的 --vibrate 会被系统忽略，
  # 声音也不会自己响 —— 必须显式带 --sound（2026-12-28 实测）。
  timeout 2 termux-notification -t "$1" -c "$2" -i "mxy-$EVENT" \
    --channel mxy --sound --vibrate "$3" --priority high
  local rc=$?
  # 通道 mxy 建好后系统会忽略通知上的 --vibrate，必须自己震一下
  if [ "${4:-0}" -gt 0 ] 2>/dev/null; then
    # 通知的提示音有几百毫秒起播延迟，先等一下再震才对得上
    sleep 0.45
    timeout 1.5 termux-vibrate -f -d "$4" >/dev/null 2>&1
  fi
  log "通知「$1」rc=$rc"
  return $rc
}

case "$EVENT" in
  turn_end)
    # 金额挂在标题里，通知收起时也能直接看到，不用点开
    COST=$(get_cost)
    if [ -n "$COST" ]; then
      notify "✅ 回复完成 · $COST" "$(get_summary)" "0,180" 150
    else
      notify "✅ 回复完成" "$(get_summary)" "0,180" 150
    fi
    log "完成 TURN=$TURN 花费=${COST:-未知}"
    ;;
  turn_error)
    # 分类原因，方便一眼看出是网络问题还是配置问题
    detail="${MXY_ERROR:-未知}"
    [ -n "${MXY_ERROR_KIND:-}" ] && detail="${MXY_ERROR_KIND} ｜ $detail"
    [ -n "${MXY_CURL_CODE:-}" ] && detail="$detail ｜ curl ${MXY_CURL_CODE}"
    notify "❌ 出错" "$detail" "0,150,180,150" 300
    log "出错 TURN=$TURN KIND=${MXY_ERROR_KIND:-} CURL=${MXY_CURL_CODE:-} HTTP=${MXY_HTTP_CODE:-} 原因=${MXY_ERROR:-}"
    ;;
  *) echo "用法: mxy_notify.sh turn_end|turn_error" >&2; exit 2 ;;
esac
exit 0