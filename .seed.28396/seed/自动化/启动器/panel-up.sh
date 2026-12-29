#!/data/data/com.termux/files/usr/bin/bash
# 启动器：/sdcard 是 noexec，所以入口必须放 Termux 私有目录。
# 真正的逻辑在 /sdcard/MXY/自动化/面板/自动拉起.sh
#
#   bash ~/.local/bin/panel-up.sh          静默检查（给钩子/开机用）
#   bash ~/.local/bin/panel-up.sh -v       说一句结果
exec /data/data/com.termux/files/usr/bin/bash "/sdcard/MXY/自动化/面板/自动拉起.sh" "$@"
