#!/bin/bash
# ============================================================
# 换手机后把日常工具装回来（都在 pkg 源里，联网一条命令）
#
# 用法:
#   bash 自动化/装机/装工具.sh            只装小工具（约 23MB deb）
#   bash 自动化/装机/装工具.sh --大件     连 node/ffmpeg/numpy 一起装（约 160MB）
#
# 不放进部署包的理由：这些 pkg 源里现成，换手机本来就要联网；
# 塞进包每次发版都要多带 23MB，只在省一条命令。
# ============================================================
set -u

小件="ripgrep jq file 7zip aapt sqlite rsync fzf wget dnsutils tmux libc++"

echo "━━━ pkg update ━━━"
pkg update -y

echo "━━━ 装小工具 ━━━"
pkg install -y $小件

if [ "${1:-}" = "--大件" ]; then
    echo "━━━ 装大件（node / ffmpeg / numpy）━━━"
    pkg install -y nodejs-lts ffmpeg python-numpy
fi

echo
echo "━━━ 装好了 ━━━"
for c in rg jq file 7z aapt sqlite3 rsync fzf wget dig tmux node ffmpeg; do
    command -v "$c" >/dev/null 2>&1 && echo "  有  $c" || echo "  没  $c"
done
python3 -c "import numpy, requests, bs4" 2>/dev/null && echo "  有  python: numpy requests bs4" || echo "  没  python: numpy/requests/bs4"
echo
echo "（Python 那三个：pip install requests beautifulsoup4；numpy 用 pkg install python-numpy）"
