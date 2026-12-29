#!/bin/bash
# 连副机（iQOO Z5，Tailscale __PEER_IP__:2223）跑一条命令
# 用法: bash 自动化/副机/连.sh "<命令>" [root]
#   root -> 整条包进 su -c '...'（命令里别带单引号）
# 说明见 skills/副机.md
set -u
IP=__PEER_IP__
PORT=2223
CMD="${1:?用法: 连.sh \"<命令>\" [root]}"
if [ "${2:-}" = "root" ]; then
    CMD="su -c '$CMD'"
fi
timeout 60 proot-distro login debian -- ssh -o BatchMode=yes -o ConnectTimeout=8 -p "$PORT" "$IP" "$CMD" 2>&1
