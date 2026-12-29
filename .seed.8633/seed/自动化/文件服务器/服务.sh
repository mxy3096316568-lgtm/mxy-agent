#!/data/data/com.termux/files/usr/bin/bash
# 换手机用的本地文件服务器：把装机器需要的文件挂在 HTTP 上，另一台手机浏览器下载。
#
# 用法：
#   bash 自动化/文件服务器/服务.sh start    # 起服务（默认 8000 端口）
#   bash 自动化/文件服务器/服务.sh stop     # 停
#   bash 自动化/文件服务器/服务.sh status   # 看状态 + 本机地址
#
# 文件放在 自动化/文件服务器/包/ 里，改完不用重启。
# 首页 http://<本机IP>:8000/ 会列出所有文件并给出安装命令。

set -u
DIR="$(cd "$(dirname "$0")" && pwd)"
PORT=8000
PIDF="$DIR/.pid"
LOG="$DIR/服务.log"

addr() {
    ifconfig 2>/dev/null | grep -w "inet" | grep -v 127.0.0.1 | awk '{print $2}' | head -1
}

case "${1:-status}" in
    start)
        if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
            echo "已在跑，PID $(cat "$PIDF")"
        else
            setsid python3 "$DIR/server.py" "$PORT" >> "$LOG" 2>&1 &
            echo $! > "$PIDF"
            sleep 1
        fi
        echo "地址：http://$(addr):$PORT/"
        ;;
    stop)
        if [ -f "$PIDF" ]; then
            kill "$(cat "$PIDF")" 2>/dev/null
            rm -f "$PIDF"
            echo "已停"
        else
            echo "没在跑"
        fi
        ;;
    status)
        if [ -f "$PIDF" ] && kill -0 "$(cat "$PIDF")" 2>/dev/null; then
            echo "在跑，PID $(cat "$PIDF")"
        else
            echo "没在跑"
        fi
        echo "地址：http://$(addr):$PORT/"
        ;;
    *)
        echo "用法：bash $0 start|stop|status"
        ;;
esac
