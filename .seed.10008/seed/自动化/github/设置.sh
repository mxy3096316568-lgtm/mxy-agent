#!/data/data/com.termux/files/usr/bin/bash
# 绑定 GitHub：保存 token → 建私有仓库 → 设 remote → 首次推送
# 用法：bash 自动化/github/设置.sh <你的token>
set -u

TOK="${1:-}"
if [ -z "$TOK" ]; then
  echo "用法: bash 自动化/github/设置.sh <token>"
  echo "token 在 https://github.com/settings/tokens 生成，勾 repo 权限"
  exit 1
fi

D=$HOME/.mxy-git
mkdir -p "$D"
printf '%s' "$TOK" > "$D/token"
chmod 600 "$D/token"

echo "== 1. 验证 token =="
U=$(curl -s -H "Authorization: Bearer $TOK" -H "Accept: application/vnd.github+json" https://api.github.com/user \
    | sed -n 's/.*"login": *"\([^"]*\)".*/\1/p' | head -1)
if [ -z "$U" ]; then
  echo "token 无效，或没联网"
  exit 1
fi
echo "账号: $U"

echo "== 2. 建私有仓库 =="
for R in mxy-kernel mxy-workspace; do
  CODE=$(curl -s -o /dev/null -w '%{http_code}' -X POST \
    -H "Authorization: Bearer $TOK" -H "Accept: application/vnd.github+json" \
    -d "{\"name\":\"$R\",\"private\":true,\"description\":\"MXY $R\"}" \
    https://api.github.com/user/repos)
  case "$CODE" in
    201) echo "$R 已创建" ;;
    422) echo "$R 已存在，直接用" ;;
    *)   echo "$R 创建返回 $CODE（继续试推送）" ;;
  esac
done

echo "== 3. 写凭据 =="
printf 'https://%s:%s@github.com\n' "$U" "$TOK" > "$HOME/.git-credentials"
chmod 600 "$HOME/.git-credentials"
git config --global credential.helper store
git config --global user.name  "MXY"
git config --global user.email "$U@users.noreply.github.com"
git config --global http.postBuffer 524288000

echo "== 4. 设 remote =="
GK="git --git-dir=$D/kernel --work-tree=$HOME/src834/mxy-src"
GW="git --git-dir=$D/ws --work-tree=/sdcard/MXY"
$GK remote remove origin 2>/dev/null
$GW remote remove origin 2>/dev/null
$GK remote add origin "https://github.com/$U/mxy-kernel.git"
$GW remote add origin "https://github.com/$U/mxy-workspace.git"

printf 'USER=%s\n' "$U" > "$D/github.cfg"
echo "== 完成，接着跑 推送.sh =="
