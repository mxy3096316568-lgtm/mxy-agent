#!/data/data/com.termux/files/usr/bin/bash
# 启动器：/sdcard 是 noexec，所以作业入口必须放 Termux 私有目录。
# 真正的逻辑在 /sdcard/MXY/自动化/用量日志/定时检查.sh
exec /data/data/com.termux/files/usr/bin/bash "/sdcard/MXY/自动化/用量日志/定时检查.sh"