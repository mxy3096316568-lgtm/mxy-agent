#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
#  Termux 保活 —— 保活只做唤醒锁，不用 root
#
#  用法（/sdcard 是 noexec，必须用 bash 跑）：
#      bash 自动化/保活/termux保活.sh --check    # 看唤醒锁状态
#      bash 自动化/保活/termux保活.sh --quick    # 加唤醒锁（重启会丢，钩子每轮补一次）
#      bash 自动化/保活/termux保活.sh --apply    # 同 --quick（老参数名留着）
#
#  只做 termux-wake-lock 一件：CPU 不休眠，Termux 不被冻住。
#  doze 白名单 / 待机分区 / 幻影进程 / oom_score_adj 那些都要 root，
#  权限闸门 dshroot 已经移除了（内核 9.1.3），这些项不再检查。
# ============================================================
set -u

MODE="${1:---check}"

# Termux 自己的唤醒锁有没有持有：问 termux-api 会卡，就按「刚才没报错」当已加
add_lock() {
    local quiet="${1:-}"
    if termux-wake-lock 2>/dev/null; then
        [ -n "$quiet" ] || echo "  唤醒锁            已加"
    else
        [ -n "$quiet" ] || echo "  唤醒锁            加失败"
        return 1
    fi
}

check() {
    echo "== Termux 保活现状 =="
    echo "  唤醒锁            靠 termux-wake-lock 持有（每次 --quick 补一次）"
    echo "  root 侧那些项（doze 白名单 / 待机分区 / 幻影进程 / oom）已不再管"
}

case "$MODE" in
    --check|-c) check ;;
    --quick|-q) add_lock quiet ;;  # 钩子每轮调，静默以免刷 keepalive.log
    --apply|-a) add_lock ;;
    *) echo "用法: bash $0 [--check|--quick|--apply]"; exit 2 ;;
esac
