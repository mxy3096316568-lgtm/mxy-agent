# 用法：python3 自动化/终端截屏/截屏.py   （把 curses 游戏最后一帧画成文本，开发时检查界面用）
# 换目标：抓屏程序=xxx.py 抓屏目录=/path python3 自动化/终端截屏/截屏.py
"""抓一帧 curses 画面到文本 —— 开发用，检查游戏有没有画对。
用法：python3 03-临时/抓屏.py
"""
import fcntl
import os
import pty
import re
import select
import struct
import termios
import time

os.chdir(os.environ.get('抓屏目录', '/sdcard/MXY/01-源码/终端游戏'))
os.environ['TERM'] = 'xterm-256color'
W, H = 46, 20


def 抓(pid_keys=(), 总=0.9):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp('python3', ['python3', os.environ.get('抓屏程序', '贪吃蛇.py')])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', H, W, 0, 0))

    def 读(t):
        o = b''
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.03)
            if r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    break
                if not d:
                    break
                o += d
        return o

    buf = 读(总)
    for k in pid_keys:
        os.write(fd, k)
        buf += 读(0.15)
    buf += 读(0.3)
    os.write(fd, b'q')
    读(0.4)
    try:
        os.close(fd)
    except OSError:
        pass
    return buf


def 画(buf):
    # 先去掉字符集切换序列，否则会混进 "(B"
    s = re.sub(r'\x1b[()][A-Z0-9]', '', buf.decode('utf-8', 'replace'))
    grid = [[' '] * W for _ in range(H)]
    cy = cx = 0
    i = 0
    while i < len(s):
        c = s[i]
        if c == '\x1b':
            m = re.match(r'\x1b\[([0-9;?]*)([A-Za-z])', s[i:])
            if m:
                p, cmd = m.group(1), m.group(2)
                try:
                    ns = [int(x) if x else 0 for x in p.split(';')] if p else []
                except ValueError:
                    ns = []
                if cmd == 'H':
                    cy = (ns[0] - 1) if len(ns) > 0 else 0
                    cx = (ns[1] - 1) if len(ns) > 1 else 0
                elif cmd == 'J' and (not ns or ns[0] == 2):
                    grid = [[' '] * W for _ in range(H)]
                    cy = cx = 0
                i += m.end()
                continue
            i += 1
            continue
        if c == '\n':
            cy += 1
            cx = 0
            i += 1
            continue
        if c == '\r':
            cx = 0
            i += 1
            continue
        if 0 <= cy < H and 0 <= cx < W:
            grid[cy][cx] = c
        cx += 1
        i += 1
    return ['  ' + ''.join(r).rstrip() for r in grid if ''.join(r).strip()]


if __name__ == '__main__':
    for line in 画(抓()):
        print(line)
