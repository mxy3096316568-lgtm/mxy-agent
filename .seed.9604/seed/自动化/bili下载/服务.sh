#!/data/data/com.termux/files/usr/bin/bash
# B站下载小网页的开关（用的时候开，用完关，不占内存）
#
# 用法：
#   bash 自动化/bili下载/服务.sh toggle   # 一键切换：开着就关，关着就开（面板按钮用这个）
#   bash 自动化/bili下载/服务.sh start    # 开（8099 端口）
#   bash 自动化/bili下载/服务.sh stop     # 关
#   bash 自动化/bili下载/服务.sh status   # 看状态
#   bash 自动化/bili下载/服务.sh restart  # 重开
#
# 开了之后手机浏览器打开 http://127.0.0.1:8099/
# 登录要重新扫二维码时：python3 自动化/bili下载/登录.py

set -u
DIR="$(cd "$(dirname "$0")" && pwd)"
PORT=8099
PIDF="$DIR/.pid"
LOG="$DIR/服务.log"

is_up() {
    [ -f "$PIDF" ] || return 1
    local pid
    pid=$(cat "$PIDF" 2>/dev/null)
    [ -n "$pid" ] || return 1
    kill -0 "$pid" 2>/dev/null
}

case "${1:-status}" in
    toggle)
        if is_up; then
            bash "$0" stop
        else
            bash "$0" start
        fi
        ;;
    start)
        if is_up; then
            echo "已经在跑了 pid=$(cat "$PIDF")"
        else
            nohup python3 -u "$DIR/网页.py" > "$LOG" 2>&1 < /dev/null &
            echo $! > "$PIDF"
            sleep 2
            if is_up; then
                echo "开了 -> http://127.0.0.1:$PORT/"
            else
                echo "起不来，看日志：$LOG"
                tail -5 "$LOG"
            fi
        fi
        ;;
    stop)
        if is_up; then
            kill "$(cat "$PIDF")" 2>/dev/null
            sleep 1
            rm -f "$PIDF"
            echo "关了"
        else
            rm -f "$PIDF"
            echo "本来就没开"
        fi
        ;;
    restart)
        bash "$0" stop
        bash "$0" start
        ;;
    status)
        if is_up; then
            echo "在跑 pid=$(cat "$PIDF")"
            grep VmRSS "/proc/$(cat "$PIDF")/status" 2>/dev/null | awk '{print "内存 "$2" kB"}'
            echo "地址：http://127.0.0.1:$PORT/"
        else
            echo "没开"
        fi
        ;;
    *)
        echo "用法：bash $0 start|stop|status|restart"
        ;;
esac
