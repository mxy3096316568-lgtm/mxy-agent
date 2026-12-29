#!/bin/bash
# 主机 → 副机 传文件：走阿里云 OSS 中转（不走慢的 ssh/scp）
# 用法: bash 自动化/副机/传云.sh <本地文件> [远端文件名]
#   主机上传到 OSS 的 副机/上传/<名>，生成预签名链接，再让副机用 dl.py 下到 ~/<名>
#   副机 DNS 坏了 → 必须用 ~/dl.py（自己 UDP 问 223.5.5.5）
cd /sdcard/MXY || exit 1
SRC="${1:?用法: 传云.sh <本地文件> [远端文件名]}"
NAME="${2:-$(basename "$SRC")}"
[ -f "$SRC" ] || { echo "本地文件不存在: $SRC"; exit 2; }

echo "[1/3] 主机上传 $NAME 到阿里云 OSS ..."
bash 阿里云OSS/oss.sh put "$SRC" "副机/上传/$NAME" >03-临时/.传云.log 2>&1
rc=$?
tail -c 200 03-临时/.传云.log | tr -d '\r' | tail -1
[ $rc -eq 0 ] || { echo "上传失败 rc=$rc"; exit 1; }

echo "[2/3] 副机下载 ..."
# 副机 curl 解析不了域名（走 CDN 的下载链接直接失败），用 ~/dl.py 自己 UDP 查 DNS
# ~/dl.py 源文件在 自动化/副机/dl.py，副机没有时下面会 base64 推过去
if ! timeout 60 bash 自动化/副机/连.sh "ls ~/dl.py" 2>&1 | grep -q dl.py; then
  B64=$(base64 -w0 自动化/副机/dl.py)
  timeout 90 bash 自动化/副机/连.sh "echo $B64 | base64 -d > ~/dl.py" 2>&1 | tail -1
fi
URL=$(bash 阿里云OSS/oss.sh sign "副机/上传/$NAME" 7200)
timeout 300 bash 自动化/副机/连.sh "export PATH=/data/data/com.termux/files/usr/bin:\$PATH; cd /data/data/com.termux/files/home && python3 ~/dl.py '$URL' ~/$NAME 2>&1 | tail -2" 2>&1 | tail -3

echo "[3/3] 副机确认 ..."
timeout 60 bash 自动化/副机/连.sh "ls -l ~/$NAME" 2>&1 | tail -2
