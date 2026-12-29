#!/bin/bash
# 副机拉起 Via 浏览器，并确认前台是谁
# 用法: bash 自动化/副机/开Via.sh
set -u
A="proot-distro login debian -- ssh -o BatchMode=yes -o ConnectTimeout=8 -p 2223 __PEER_IP__"
timeout 60 $A "su -c 'am start -n mark.via/.Shell'" 2>&1 | tail -5
timeout 40 $A "su -c 'dumpsys activity activities | grep -i resumed'" 2>&1 | tail -3
