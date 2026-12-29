#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
给一个 B 站链接（收藏夹 / 视频 / 合集），用 yt-dlp 下最高画质。
用法:
  python3 自动化/bili下载/下载.py <url> [输出目录] [最多几个]
  输出目录默认 /sdcard/MXY/04-成品/bilibili
登录过的 cookie（~/.bili_cookie.txt）会自动带上，能下 1080p。
"""
import os
import subprocess
import sys

COOKIE = os.path.expanduser("~/.bili_cookie.txt")
DEFAULT_OUT = "/sdcard/MXY/04-成品/bilibili"
UA = ("Mozilla/5.0 (Linux; Android 12) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/120.0.0.0 Mobile Safari/537.36")


def build_cmd(url, out, limit=None):
    cmd = [
        "yt-dlp",
        "--no-warnings",
        "--newline",
        "--no-mtime",
        "-f", "bv*+ba/b",
        "--merge-output-format", "mp4",
        "-o", os.path.join(out, "%(title).80s_%(id)s.%(ext)s"),
        "--referer", "https://www.bilibili.com/",
    ]
    if os.path.exists(COOKIE):
        cmd += ["--cookies", COOKIE]
    if limit:
        cmd += ["--playlist-items", "1-%d" % int(limit)]
    cmd += ["--", url]
    return cmd


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    url = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_OUT
    limit = sys.argv[3] if len(sys.argv) > 3 else None
    os.makedirs(out, exist_ok=True)
    cmd = build_cmd(url, out, limit)
    print("输出:", out)
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
