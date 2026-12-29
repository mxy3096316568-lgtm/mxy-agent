#!/data/data/com.termux/files/usr/bin/bash
# 自动备份到阿里云 OSS —— 每 6 小时一次（job 6006 每 30 分钟叫一次，脚本自己判）
# 用法：bash 自动化/阿里云OSS/自动备份.sh [--force]
# 干两件事：
#   1) 最新部署包 /sdcard/csagent/mxy-c-*.sh → OSS 部署/<同名>（大小没变不重传）
#   2) 整个工作区 → OSS 工作区/工作区-最新.tar.gz（覆盖同一个 key，不堆版本）
#      .会话 不打包（2026-12-25 用户拍板），历史会话不留云端备份
# 日志：~/.mxy/oss-backup.log   上次成功：~/.mxy/oss-last
set -u

W=/sdcard/MXY
LOG="$HOME/.mxy/oss-backup.log"
STAMP="$HOME/.mxy/oss-last"
PERIOD=21600   # 6 小时
mkdir -p "$HOME/.mxy"
cd "$W" || exit 1

if [ "${1:-}" != "--force" ] && [ -f "$STAMP" ]; then
    last=$(cat "$STAMP" 2>/dev/null || echo 0)
    now=$(date +%s)
    if [ $((now - last)) -lt "$PERIOD" ]; then
        exit 0
    fi
fi

echo "[$(date '+%F %T')] 开始" >> "$LOG"

# 1) 部署包（只同步最新一份）
SRC_DEPLOY=$(ls -1t /sdcard/csagent/mxy-c-*.sh 2>/dev/null | head -1)
if [ -n "$SRC_DEPLOY" ]; then
    BN=$(basename "$SRC_DEPLOY")
    S1=$(stat -c%s "$SRC_DEPLOY" 2>/dev/null || echo 0)
    S2=$(bash "$W/阿里云OSS/oss.sh" size "部署/$BN" 2>/dev/null | tr -dc '0-9')
    if [ "$S1" = "$S2" ] && [ "$S1" != "0" ]; then
        echo "[$(date '+%F %T')] 部署包 $BN 已是最新 ($S1)" >> "$LOG"
    else
        bash "$W/阿里云OSS/oss.sh" put "$SRC_DEPLOY" "部署/$BN" >> "$LOG" 2>&1 \
            && echo "[$(date '+%F %T')] 部署包 $BN 已传 ($S1)" >> "$LOG" \
            || { echo "[$(date '+%F %T')] 部署包 $BN 上传失败" >> "$LOG"; exit 1; }
    fi
fi

# 2) 工作区（覆盖同一个 key）
if bash "$W/自动化/阿里云OSS/上传工作区.sh" --key "工作区/工作区-最新.tar.gz" >> "$LOG" 2>&1; then
    echo "[$(date '+%F %T')] 工作区 OK" >> "$LOG"
else
    echo "[$(date '+%F %T')] 工作区 失败" >> "$LOG"
    exit 1
fi

date +%s > "$STAMP"
echo "[$(date '+%F %T')] 完成" >> "$LOG"
exit 0
