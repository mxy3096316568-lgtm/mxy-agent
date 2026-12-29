#!/bin/bash
# 副机亮屏永久 + 插电常亮（改前先读旧值，要还原就照读回的值写回去）
# 用法: bash 自动化/副机/设常亮.sh
set -u
A="proot-distro login debian -- ssh -o BatchMode=yes -o ConnectTimeout=8 -p 2223 __PEER_IP__"
echo "--- 改前 ---"
timeout 40 $A "su -c 'settings get system screen_off_timeout'; su -c 'settings get secure stay_on_while_plugged_in'" 2>&1
timeout 40 $A "su -c 'settings put system screen_off_timeout 2147483647'" 2>&1
timeout 40 $A "su -c 'settings put secure stay_on_while_plugged_in 7'" 2>&1
echo "--- 读回 ---"
timeout 40 $A "su -c 'settings get system screen_off_timeout'; su -c 'settings get secure stay_on_while_plugged_in'" 2>&1
