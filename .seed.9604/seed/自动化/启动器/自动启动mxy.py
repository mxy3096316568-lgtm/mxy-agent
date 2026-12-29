#!/usr/bin/env python3
# 打开 Termux 时自动拉起 MXY，但一次「开 App」只拉一次。
#
# 用法（挂在 ~/.bashrc 最后一行就行）：
#   python3 /sdcard/MXY/自动化/启动器/自动启动mxy.py
#
# 规则：
#   - 记 ~/.mxy/autostart.state 里的 TERMUX_APP_PID；同一个 APP_PID 再来就直接退出
#   - 已经有 mxy 在跑（别的会话里开着）也不重复拉
#   - 退出 mxy 后不会自动重启（没有 while 循环，就是这一次）
#   - 想临时禁用：touch ~/.mxy/autostart.off
#   - mxy 起来后约 2 秒顺手把面板网页拉起（以前要等第一条消息的 turn_start 才拉，
#     所以开 Termux 后网页总是「还没起来」）

import os
import sys
import time

STATE = os.path.expanduser("~/.mxy/autostart.state")
OFF = os.path.expanduser("~/.mxy/autostart.off")
LOG = os.path.expanduser("~/.mxy/autostart.log")
MXY = "/data/data/com.termux/files/usr/bin/mxy"


def log(msg):
    try:
        with open(LOG, "a") as f:
            f.write(msg + "\n")
    except Exception:
        pass


def mxy_running():
    # mxy 的 cmdline 可能只是短名 "mxy"，也可能带全路径，两种情况都算
    # （注意别把 python3 …/自动启动mxy.py 自己算进去）
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        if pid == str(os.getpid()):
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                raw = f.read().decode("utf-8", "ignore")
        except Exception:
            continue
        if not raw:
            continue
        parts = [x for x in raw.split("\0") if x]
        if not parts:
            continue
        head = os.path.basename(parts[0])
        if head == "mxy" or parts[0].endswith("/usr/bin/mxy"):
            return True
        try:
            if os.path.realpath("/proc/%s/exe" % pid) == os.path.realpath(MXY):
                return True
        except Exception:
            pass
    return False


PANEL_UP = "/data/data/com.termux/files/home/.local/bin/panel-up.sh"
PANEL_DELAY = 2.0


def 延迟拉面板():
    """2 秒后拉面板网页：独立进程，不阻塞终端、不等它起来。

    双 fork：中间那层立刻退出并被这里 wait 掉（不留僵尸），
    干活的孙子进程被 init 领走，跟 mxy 没关系。
    """
    try:
        pid = os.fork()
        if pid != 0:
            os.waitpid(pid, 0)
            return
        os.setsid()
        if os.fork() != 0:
            os._exit(0)
        time.sleep(PANEL_DELAY)
        devnull = os.open(os.devnull, os.O_RDWR)
        os.dup2(devnull, 0)
        os.dup2(devnull, 1)
        os.dup2(devnull, 2)
        os.execv("/data/data/com.termux/files/usr/bin/bash", ["bash", PANEL_UP])
    except Exception:
        pass


def main():
    # 已经在这个进程里被拉过了（防止嵌套 bash 重复触发）
    if os.environ.get("MXY_AUTOSTART_DONE") == "1":
        return 0
    if os.path.exists(OFF):
        return 0

    app_pid = os.environ.get("TERMUX_APP_PID", "")
    last = ""
    if os.path.exists(STATE):
        try:
            last = open(STATE).read().strip()
        except Exception:
            last = ""
    if app_pid and app_pid == last:
        return 0  # 这次开 App 已经拉过了

    if mxy_running():
        log("已有一个 mxy 在跑，只记状态不重复拉")
        if app_pid:
            open(STATE, "w").write(app_pid)
        return 0

    if app_pid:
        open(STATE, "w").write(app_pid)
    log("启动 mxy (TERMUX_APP_PID=%s)" % app_pid)

    延迟拉面板()
    env = dict(os.environ)
    env["MXY_AUTOSTART_DONE"] = "1"
    os.execve(MXY, [MXY], env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
