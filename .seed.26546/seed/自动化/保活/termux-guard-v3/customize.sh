#!/system/bin/sh
# termux-guard v3.0 安装脚本：停用旧的 99-sshd.sh（它 uid 写错、配置路径不存在，和新心跳打架）
ui_print "- Termux 常驻守卫 v3.0"
OLD=/data/adb/service.d/99-sshd.sh
if [ -f "$OLD" ]; then
  mv -f "$OLD" "$OLD.bak" 2>/dev/null
  ui_print "- 旧的 99-sshd.sh 已停用（改名为 99-sshd.sh.bak，放在原目录）"
fi
ui_print "- 装完重启生效。日志：/data/local/tmp/termux-guard.log"
