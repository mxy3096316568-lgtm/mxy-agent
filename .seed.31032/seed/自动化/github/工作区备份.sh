#!/data/data/com.termux/files/usr/bin/bash
# 工作区定时备份：把 脚本/文档/技能/源码 覆盖推到 GitHub 私有库 mxy-workspace
# 用法：
#   bash 自动化/github/工作区备份.sh          # 距上次成功不到 6 小时就跳过
#   bash 自动化/github/工作区备份.sh --force  # 立刻强制推一次
#
# 覆盖式：每次只留一个提交，--force 推，远端不会有历史堆积。
# 排除清单在 ~/.mxy-git/ws-exclude（03-临时/ 04-成品/ .会话/ Token/ 配置/config.txt 等）
#
# 日志：~/.mxy/ws-backup.log   上次成功时间：~/.mxy-git/ws-last
set -u

G=$HOME/.mxy-git/ws
W=/sdcard/MXY
GIT="git --git-dir=$G --work-tree=$W"
LOG=$HOME/.mxy/ws-backup.log
STAMP=$HOME/.mxy-git/ws-last
PERIOD=21600   # 6 小时

mkdir -p "$(dirname "$LOG")"

log() { echo "[$(date '+%F %T')] $*" >> "$LOG"; }

# 日志超过 100KB 只留最后 200 行
if [ -f "$LOG" ] && [ "$(stat -c%s "$LOG" 2>/dev/null || echo 0)" -gt 102400 ]; then
    tail -200 "$LOG" > "$LOG.tmp" && mv "$LOG.tmp" "$LOG"
fi

if [ "${1:-}" != "--force" ] && [ -f "$STAMP" ]; then
    last=$(cat "$STAMP" 2>/dev/null || echo 0)
    now=$(date +%s)
    if [ $((now - last)) -lt "$PERIOD" ]; then
        exit 0
    fi
fi

cd "$W" || exit 1

# 0. 同步最新部署包到 部署包/（只留最新一份；大小没变就不重复拷）
SRC_DEPLOY=$(ls -1t /sdcard/csagent/mxy-c-*.sh 2>/dev/null | head -1)
if [ -n "$SRC_DEPLOY" ]; then
    mkdir -p "$W/部署包"
    BN=$(basename "$SRC_DEPLOY")
    find "$W/部署包" -maxdepth 1 -name 'mxy-c-*.sh' ! -name "$BN" -delete 2>/dev/null
    S1=$(stat -c%s "$SRC_DEPLOY" 2>/dev/null || echo 0)
    S2=$(stat -c%s "$W/部署包/$BN" 2>/dev/null || echo -1)
    if [ "$S1" != "$S2" ]; then
        cp "$SRC_DEPLOY" "$W/部署包/$BN.part" && mv "$W/部署包/$BN.part" "$W/部署包/$BN"
        log "部署包已更新 $BN（$S1 字节）"
    fi
fi

# 1. 收进所有改动
$GIT add -A >> "$LOG" 2>&1 || { log "add 失败"; exit 1; }

# 1b. 已进库但后来被 exclude 的文件，从索引里摘掉（不然 add -A 不会动它们）
$GIT ls-files -c -i --exclude-standard -z | while IFS= read -r -d '' F; do
    $GIT rm --cached -q -- "$F" 2>/dev/null
done

# 2. 敏感信息自检：命中就中止，绝不推出去
NTOK=$(cat "$HOME/.mxy/notify-token" 2>/dev/null)
PAT="__PHONE__|__PASS_FRAG__|__MXY_API_KEY__\.|sk[-]sp[-]|gh[p]_[A-Za-z0-9]{20,}|github[_]pat_[A-Za-z0-9_]{20,}|DAV_PASS=[A-Za-z0-9+/]{8,}|LTAI[A-Za-z0-9]{12,}|${NTOK}"
[ -n "$NTOK" ] || PAT="__PHONE__|__PASS_FRAG__|__MXY_API_KEY__\.|sk[-]sp[-]|gh[p]_[A-Za-z0-9]{20,}|github[_]pat_[A-Za-z0-9_]{20,}|DAV_PASS=[A-Za-z0-9+/]{8,}|LTAI[A-Za-z0-9]{12,}"
# 自检规则本身含关键词，跳过这几个「找敏感词的脚本」
SKIP='^\(自动化/github/推送.sh\|自动化/github/工作区备份.sh\|自动化/内核打包/建seed.py\|02-文档/内核9\.0\.5-防注入改动说明\.md\)'
HIT=$($GIT ls-files | grep -v "$SKIP" | tr '\n' '\0' | xargs -0 -I{} grep -l -E "$PAT" "$W/{}" 2>/dev/null | head -5)
if [ -n "$HIT" ]; then
    log "发现敏感信息，已中止：$HIT"
    exit 1
fi

# 3. 只留一个提交（覆盖式）
TREE=$($GIT write-tree) || { log "write-tree 失败"; exit 1; }
N=$($GIT ls-files | wc -l)
MSG="工作区备份 $(date '+%F %H:%M')（${N} 个文件）"
COMMIT=$(echo "$MSG" | $GIT commit-tree "$TREE") || { log "commit-tree 失败"; exit 1; }
$GIT update-ref refs/heads/main "$COMMIT" || { log "update-ref 失败"; exit 1; }
$GIT symbolic-ref HEAD refs/heads/main

# 4. 推（force，远端只保留这一个提交）
DNS_IP=20.205.243.166
OUT=""
if ! OUT=$(GIT_TERMINAL_PROMPT=0 timeout 900 $GIT push -f origin main 2>&1); then
    log "直连失败，改用 $DNS_IP 再试"
    OUT=$(GIT_TERMINAL_PROMPT=0 timeout 900 $GIT -c http.curloptResolve=github.com:443:$DNS_IP push -f origin main 2>&1) || {
        log "推送失败：$(echo "$OUT" | tail -3)"; exit 1; }
fi

# 5. 本地也清掉旧对象，控制体积
$GIT reflog expire --expire=now --all 2>/dev/null
$GIT gc --prune=now --quiet 2>/dev/null

date +%s > "$STAMP"
log "完成 $MSG"
exit 0
