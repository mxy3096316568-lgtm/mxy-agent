#!/data/data/com.termux/files/usr/bin/bash
# 一键备份：工作区 + 私有文件
# 真正逻辑在 Python 里（Termux 没装 zip 命令，用 Python 自带 zipfile）
exec python3 /sdcard/MXY/自动化/部署/备份.py "$@"