#!/data/data/com.termux/files/usr/bin/bash
# 把「整个工作区」打包上传到阿里云 OSS —— 换手机时靠它把脚本/文档/配置全搬回来
# 用法：bash 自动化/阿里云OSS/上传工作区.sh [--list]
# 产物：OSS 工作区/工作区-YYYYMMDD-HHMM.tar.gz
#
# 口径（用户 12-18 定）：
#   01-源码、03-临时、04-成品、部署包 → 只留空文件夹占位（成品/生成物不上传）
#   123云盘、坚果云 → 整个跳过（已停用）
#   其余目录（自动化/02-文档/05-交接/配置/工具包/skills/plugins/阿里云OSS/Token）→ 全传
#   .会话 → 跳过（2026-12-25 用户拍板：历史会话不留云端备份）
set -u

W=/sdcard/MXY
LOG="$W/03-临时/上传工作区.log"
TMPD="$W/03-临时/_工作区空壳"
OUT="$W/03-临时/工作区-$(date +%Y%m%d-%H%M%S).tar.gz"
LOCK="$W/03-临时/.上传工作区.lock"
KEY="工作区/$(basename "$OUT")"
# --key <云端key>：覆盖指定 key（自动备份.sh 用固定的 工作区/工作区-最新.tar.gz）
if [ "${1:-}" = "--key" ] && [ -n "${2:-}" ]; then KEY="$2"; fi

cd "$W" || exit 1

# 同一时间只允许一个打包上传在跑（定时任务和手动撞一起会互相打断）
if mkdir "$LOCK" 2>/dev/null; then
    trap 'rmdir "$LOCK" 2>/dev/null' EXIT
else
    echo "[$(date '+%F %T')] 已有一次在跑，跳过" >> "$LOG"
    exit 0
fi

# 空壳目录：tar 里保留目录本身，不装内容
EMPTY="01-源码 03-临时 04-成品 部署包"
FULL="自动化 02-文档 05-交接 配置 工具包 skills plugins 阿里云OSS Token 01-源码/手机助手"
# 手机助手成品 apk 单独带上（04-成品 其余仍为空壳，比如 备份/ 有 231MB）
APK=$(ls -1t "$W"/04-成品/手机助手-*.apk 2>/dev/null | head -1)
[ -n "$APK" ] && FULL="$FULL 04-成品/$(basename "$APK")"

mkdir -p "$TMPD"
for d in $EMPTY; do mkdir -p "$TMPD/$d"; done

if [ "${1:-}" = "--list" ]; then
    echo "== 空壳: $EMPTY"
    echo "== 全传: $FULL"
    tar czf /dev/null -v -C "$W" $FULL 2>&1 | grep -v '/$' | wc -l
    exit 0
fi

echo "[$(date '+%F %T')] 开始打包" >> "$LOG"
# .会话 的当前 json 一直在写，tar 会报 file changed（退出码 1）；只认 >1 为真失败
tar czf "$OUT" --warning=no-file-changed -C "$W" $FULL -C "$TMPD" $EMPTY 2>>"$LOG"; RC=$?
rm -rf "$TMPD" 2>/dev/null
if [ "$RC" -gt 1 ]; then echo "[$(date '+%F %T')] 打包失败 rc=$RC" >> "$LOG"; exit 1; fi
SZ=$(stat -c%s "$OUT")
echo "[$(date '+%F %T')] 打包完成 $OUT ($SZ)" >> "$LOG"

bash "$W/阿里云OSS/oss.sh" put "$OUT" "$KEY" >> "$LOG" 2>&1
RS=$(bash "$W/阿里云OSS/oss.sh" size "$KEY" 2>/dev/null | tr -dc '0-9')
if [ "$RS" = "$SZ" ]; then
    echo "[$(date '+%F %T')] OK $KEY ($SZ)" >> "$LOG"
    rm -f "$OUT"
else
    echo "[$(date '+%F %T')] 失败 远端=$RS 本地=$SZ 本地包保留 $OUT" >> "$LOG"
    exit 1
fi
