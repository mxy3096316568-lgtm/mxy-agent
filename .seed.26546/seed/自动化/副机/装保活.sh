#!/bin/bash
# 给副机装/重装 termux-guard 保活模块（装完手动 reboot，约 4 分钟 SSH 才回来）
# 用法: bash 自动化/副机/装保活.sh [zip路径]
set -u
IP=__PEER_IP__
PORT=2223
ZIP="${1:-/sdcard/MXY/04-成品/termux-guard-v3.1.zip}"
[ -f "$ZIP" ] || { echo "找不到 $ZIP"; exit 1; }
echo "== scp 到副机 home =="
timeout 120 proot-distro login debian -- scp -o BatchMode=yes -o ConnectTimeout=10 -P "$PORT" "$ZIP" "$IP:/data/data/com.termux/files/home/tg.zip"
echo "rc=$?"
echo "== magisk 安装模块 =="
timeout 60 proot-distro login debian -- ssh -o BatchMode=yes -o ConnectTimeout=10 -p "$PORT" "$IP" \
    "su -c 'cp /data/data/com.termux/files/home/tg.zip /data/local/tmp/tg.zip && ls -l /data/local/tmp/tg.zip && magisk --install-module /data/local/tmp/tg.zip'" 2>&1 | tail -6
echo "装完记得: bash 自动化/副机/连.sh reboot root"
