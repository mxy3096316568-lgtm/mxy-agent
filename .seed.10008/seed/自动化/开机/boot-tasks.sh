#!/data/data/com.termux/files/usr/bin/bash
# 开机后重新挂上定时任务。
#
# 谁执行：Termux:Boot 应用，开机时自动跑 ~/.termux/boot/ 下的所有脚本。
#         没装 Termux:Boot 就不会执行，但 --persisted true 注册的任务本身能扛重启，
#         这个脚本是双保险（防止系统清掉 job）。
#
# 为什么先取消再注册：保证 job 指向的脚本和参数是最新的，
#                     避免改了启动器却还在跑旧版本。
#
# 注意：--cancel 必须写成 --cancel --job-id N，
#       只写 --cancel N 会报 "too many arguments"，什么都不会发生（老版本这里的 bug）。

set -u

LOG="/sdcard/MXY/自动化/部署/开机.log"
mkdir -p "$(dirname "$LOG")"
echo "[$(date '+%F %T')] 开机，重挂定时任务" >> "$LOG"

# job 6001 天气播报 / job 6002 用量记账 / job 6003 每日备份
# job 6004 通知服务保活（副机推通知回本机用）
# job 6005 GitHub 工作区备份 / job 6006 OSS 自动备份 / job 6007 AI 早报
for spec in "6001 weather-check.sh 900000" "6002 usage-check.sh 900000" "6003 backup-check.sh 3600000" "6004 notify-server-up.sh 900000" "6005 github-backup-check.sh 1800000" "6006 oss-backup-check.sh 1800000" "6007 ai-daily-check.sh 900000" "6008 gh-fun-check.sh 900000"; do
    jid=$(echo "$spec" | cut -d' ' -f1)
    name=$(echo "$spec" | cut -d' ' -f2)
    period=$(echo "$spec" | cut -d' ' -f3)
    script="$HOME/.local/bin/$name"

    if [ ! -f "$script" ]; then
        echo "  [$jid] 启动器缺失：$script（先跑 接线.sh）" >> "$LOG"
        continue
    fi

    termux-job-scheduler --cancel --job-id "$jid" >> "$LOG" 2>&1
    if termux-job-scheduler -s "$script" --job-id "$jid" \
           --period-ms "$period" --persisted true \
           --network any --battery-not-low false >> "$LOG" 2>&1; then
        echo "  [$jid] 已重挂 $name" >> "$LOG"
    else
        echo "  [$jid] 重挂失败 $name" >> "$LOG"
    fi
done

# 压缩代理：2026-12-27 停用 —— 内核 9.1.0 起压缩自己做，ENDPOINT 已直连
# 要恢复：把下面两行取消注释（并重跑 自动化/bili/生成配置.sh --接管）
# if [ -x "$HOME/bili/启动.sh" ]; then
#     bash "$HOME/bili/启动.sh" >> "$LOG" 2>&1
# fi

# 如果落在 6 点之后且今天还没发天气预报，立刻补一条
bash "$HOME/.local/bin/weather-check.sh" >> "$LOG" 2>&1

# 顺便刷一次今天的账单
bash "$HOME/.local/bin/usage-check.sh" >> "$LOG" 2>&1

# 本地面板：开机就拉起来（没跑才拉，幂等）
bash "$HOME/.local/bin/panel-up.sh" >> "$LOG" 2>&1

# 通知服务（副机推通知回本机的入口，没跑才拉，幂等）
bash "$HOME/.local/bin/notify-server-up.sh" >> "$LOG" 2>&1

exit 0