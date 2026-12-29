#!/data/data/com.termux/files/usr/bin/bash
# 用已登录的 gh 账号建私有仓库并首次推送
# 前置：gh auth login 已完成
set -u

D=$HOME/.mxy-git
GK="git --git-dir=$D/kernel --work-tree=$HOME/src834/mxy-src"
GW="git --git-dir=$D/ws --work-tree=/sdcard/MXY"

U=$(gh api user --jq .login 2>/dev/null)
[ -z "$U" ] && { echo "gh 未登录，先跑 gh auth login"; exit 1; }
echo "账号: $U"

# 让 git 用 gh 的凭据
git config --global credential.https://github.com.helper "!gh auth git-credential"
git config --global credential.https://gist.github.com.helper "!gh auth git-credential"
echo "凭据已接入 gh"

# 建仓库（已存在会返回错误，忽略）
for R in mxy-kernel mxy-workspace; do
  if gh repo view "$U/$R" >/dev/null 2>&1; then
    echo "$R 已存在"
  else
    gh repo create "$R" --private --description "MXY $R" 2>&1 | tail -2
  fi
done

# 设 remote
$GK remote remove origin >/dev/null 2>&1
$GW remote remove origin >/dev/null 2>&1
$GK remote add origin "https://github.com/$U/mxy-kernel.git"
$GW remote add origin "https://github.com/$U/mxy-workspace.git"
echo "remote 已设置"

printf 'USER=%s\n' "$U" > "$D/github.cfg"
echo "== 开始推送 =="
$GK push -u origin main 2>&1 | tail -3
$GK push -f origin "refs/tags/*:refs/tags/*" 2>&1 | tail -2
$GW push -u origin main 2>&1 | tail -3
echo "== 完成 =="
