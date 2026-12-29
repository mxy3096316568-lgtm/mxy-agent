#!/data/data/com.termux/files/usr/bin/bash
# 启动器：/sdcard 是 noexec，所以作业入口必须放 Termux 私有目录。
# 真正的逻辑在 /sdcard/MXY/自动化/github/工作区备份.sh
# 脚本自己判断「距上次成功是否满 6 小时」，叫一万次也只会真跑一次。
exec /data/data/com.termux/files/usr/bin/bash "/sdcard/MXY/自动化/github/工作区备份.sh"
