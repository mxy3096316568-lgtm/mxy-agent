#!/data/data/com.termux/files/usr/bin/bash
# 回复完成：通知 + 震动 + 记账
# 记账必须在通知之后 —— 通知用 exec 会顶掉后续语句，
# 所以这里不用 exec，让通知先跑完再记账。
# 两个都用 timeout 包住，任何一个卡住都不至于拖死整轮。

timeout 2.6 bash /sdcard/MXY/自动化/通知/mxy_notify.sh turn_end

# 记账：只重算今天，读 usage.log 全量重算，幂等。
# 放最后，失败了也不影响通知。
timeout 1.2 python3 /sdcard/MXY/自动化/用量日志/记账.py --today >/dev/null 2>&1

exit 0