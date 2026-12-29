#!/data/data/com.termux/files/usr/bin/bash
# 重启副机并等它回来，验证开机自启项（service.d 修DNS、termux-guard、python3）
# 用法: bash 自动化/副机/重启验证.sh [最多等秒数，默认420]
cd /sdcard/MXY || exit 1
MAX=${1:-420}
echo "[1] 发 reboot ..."
bash 自动化/副机/连.sh "svc power reboot" root >/dev/null 2>&1 || echo "  (reboot 命令没回执，正常)"

echo "[2] 等 SSH 回来（最多 ${MAX}s）..."
s=0
ok=0
while [ $s -lt $MAX ]; do
  sleep 15
  s=$((s+15))
  out=$(timeout 25 bash 自动化/副机/连.sh "echo UP" 2>/dev/null | tr -d '\r')
  case "$out" in *UP*) echo "  ok ${s}s"; ok=1; break;; esac
done
[ $ok -eq 1 ] || { echo "  SSH 超时未回来，等 ${MAX}s"; exit 1; }

echo "[3] 再等 30s 让开机脚本跑完"
sleep 30

echo "[4] 状态检查"
timeout 60 bash 自动化/副机/连.sh "export PATH=/data/data/com.termux/files/usr/bin:\$PATH; echo -n 'uptime='; cat /proc/uptime | cut -d' ' -f1; echo -n 'py='; python3 -V 2>&1; echo -n 'curl_pypi='; curl -s -m 10 -o /dev/null -w '%{http_code}\n' https://pypi.org/simple/" 2>&1 | tail -6

echo "[5] hosts bind mount 是否生效 + service.d 日志"
timeout 60 bash 自动化/副机/连.sh "grep -c pypi /system/etc/hosts; cat /data/local/tmp/mxy-hosts.log 2>&1 | tail -4; cat /data/local/tmp/termux-guard.log 2>&1 | tail -3" root 2>&1 | tail -10
