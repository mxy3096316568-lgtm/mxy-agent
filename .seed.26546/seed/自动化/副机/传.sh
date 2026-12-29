#!/bin/bash
# 把本机文件传到副机 termux home（fuse /sdcard 写不了，别往那传）
# 用法: bash 自动化/副机/传.sh <本地路径> [远端文件名]
set -u
IP=__PEER_IP__
PORT=2223
SRC="${1:?用法: 传.sh <本地路径> [远端文件名]}"
DST="/data/data/com.termux/files/home/${2:-$(basename "$SRC")}"
timeout 120 proot-distro login debian -- scp -o BatchMode=yes -o ConnectTimeout=10 -P "$PORT" "$SRC" "$IP:$DST" 2>&1
echo "rc=$?  -> $DST"
