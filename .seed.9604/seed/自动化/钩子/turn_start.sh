#!/data/data/com.termux/files/usr/bin/bash
# MXY 每轮开始时调一次：保证本地面板活着 + 补 Termux 保活（重启会丢的那几项）。
# 挂到 ~/.termux/hooks/turn_start.sh。
# 自身必须 3 秒内返回，所以只做检查 + setsid 丢后台，不等结果。
bash "$HOME/.local/bin/panel-up.sh" >> "$HOME/.mxy/panel-boot.log" 2>&1

# 唤醒锁 / oom_score_adj 重启会丢，每轮补一次（约 0.8 秒，丢后台不阻塞本轮）
setsid bash /sdcard/MXY/自动化/保活/termux保活.sh --quick \
    >> "$HOME/.mxy/keepalive.log" 2>&1 &

exit 0
