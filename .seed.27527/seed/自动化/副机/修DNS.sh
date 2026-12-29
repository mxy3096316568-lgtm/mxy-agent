#!/system/bin/sh
# 副机(termux) 域名解析修复：termux 里 curl/apt 解析不了域名，
# 用 busybox nslookup 查好 IP 写进 hosts，用 bind mount 覆盖只读的 /system/etc/hosts。
# 用法(root): sh 修DNS.sh [域名...]   不带参数用内置清单
# 开机版已装到副机 /data/adb/service.d/98-mxy-hosts.sh（等开机+联网后自动跑）
BB=/data/adb/magisk/busybox
SRC=/system/etc/hosts
H=/data/local/tmp/hosts.mxy
DOMAINS="$*"
[ -n "$DOMAINS" ] || DOMAINS="mirrors.tuna.tsinghua.edu.cn pypi.tuna.tsinghua.edu.cn packages-cf.termux.dev pypi.org files.pythonhosted.org github.com raw.githubusercontent.com mirrors.aliyun.com"

# 已经是 bind mount 状态就别再 cp（会自己覆盖自己，把文件清空）
if [ "$SRC" -ef "$H" ]; then
  :
else
  $BB cp -f "$SRC" "$H" 2>/dev/null || cat "$SRC" > "$H"
fi

for d in $DOMAINS; do
  ip=$($BB nslookup "$d" 223.5.5.5 2>/dev/null | $BB awk '/^Address [0-9]*: /{sub(/^Address [0-9]*: */,""); if ($1 != "223.5.5.5" && $1 ~ /^[0-9]+\./) {print $1; exit}}')
  if [ -n "$ip" ]; then
    echo "host: $d -> $ip"
    $BB grep -q " $d\$" "$H" 2>/dev/null || echo "$ip $d" >> "$H"
  else
    echo "host: $d -> FAILED"
  fi
done
mount -o bind "$H" "$SRC" && echo "bind OK"
