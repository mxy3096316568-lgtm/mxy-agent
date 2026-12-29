#!/data/data/com.termux/files/usr/bin/bash
# 把内核源码提交并推到 GitHub 公开仓库 mxy-agent，按版本号自动打 tag
# 用法：bash 自动化/github/推送.sh [提交说明]
#
# 仓库：https://github.com/mxy3096316568-lgtm/mxy-agent （公开）
# 本地 git 库：~/.mxy-pub/pub，work-tree 指向 ~/src834/mxy-src
# 只跟踪源码（pkg/ pkgs/ prebuilt/ mxy 由 ~/.mxy-git/exclude 排除）
set -u

G=$HOME/.mxy-pub/pub
W=$HOME/src834/mxy-src
GIT="git --git-dir=$G --work-tree=$W"
MSG="${1:-}"

VER=$(sed -n 's/.*MXY_VERSION *"\([^"]*\)".*/\1/p' "$W/src/version.h" | head -1)
echo "== 内核 $VER =="

# 敏感信息自检：命中就中止，绝不推出去
if $GIT add -A && $GIT ls-files -z | xargs -0 -I{} grep -l -E '__PHONE__|__PASS_FRAG__|__MXY_API_KEY__\.|ghp_[A-Za-z0-9]{20,}|github_pat_' "$W/{}" 2>/dev/null | grep -q .; then
    echo "✗ 发现敏感信息，已中止。检查上面列出的文件。" >&2
    exit 1
fi

if ! $GIT diff --cached --quiet; then
    $GIT commit -q -m "${MSG:-内核 $VER}"
    echo "已提交"
else
    echo "无改动"
fi

$GIT tag -f "v$VER" >/dev/null 2>&1

# DNS 兜底：github.com 域名解析被污染时直连会超时/SSL eof，换这个 IP 再试一次
DNS_IP=20.205.243.166
do_push() {
    if timeout 240 $GIT push -q "$@" 2>/dev/null; then return 0; fi
    echo "直连失败，改用 $DNS_IP 再试…" >&2
    $GIT -c http.curloptResolve=github.com:443:$DNS_IP push -q "$@" 2>&1 | tail -2
}
do_push origin main
do_push -f origin "refs/tags/v$VER"
echo "推送完成，tag=$VER"
echo "https://github.com/mxy3096316568-lgtm/mxy-agent"
echo
echo "退回到某版：bash 自动化/github/退回.sh <tag>"
