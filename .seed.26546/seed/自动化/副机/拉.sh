#!/bin/bash
# 从副机 termux home 拉文件到本机
# 用法: bash 自动化/副机/拉.sh <远端路径> <本地路径>
set -u
IP=__PEER_IP__
PORT=2223
SRC="${1:?用法: 拉.sh <远端路径> <本地路径>}"
DST="${2:?用法: 拉.sh <远端路径> <本地路径>}"
timeout 120 proot-distro login debian -- scp -o BatchMode=yes -o ConnectTimeout=10 -P "$PORT" "$IP:$SRC" "$DST" 2>&1
echo "rc=$?  -> $DST"
