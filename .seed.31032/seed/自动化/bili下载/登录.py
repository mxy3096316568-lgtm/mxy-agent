#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
B站扫码登录。成功后 cookie 存到 ~/.bili_cookie.txt
用法: python3 自动化/bili下载/登录.py
      二维码图片写到 03-临时/bili_qr.png，自动轮询直到扫码成功或超时（180秒）
"""
import json
import os
import sys
import time
import http.cookiejar
import urllib.request

import segno

UA = ("Mozilla/5.0 (Linux; Android 12) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/120.0.0.0 Mobile Safari/537.36")
COOKIE_FILE = os.path.expanduser("~/.bili_cookie.txt")
QR_PNG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../03-临时/bili_qr.png")


def _get(url, opener, timeout=25):
    req = urllib.request.Request(url, headers={"User-Agent": UA,
                                              "Referer": "https://www.bilibili.com/"})
    return json.loads(opener.open(req, timeout=timeout).read().decode("utf-8", "ignore"))


def save_cookies(jar):
    lines = ["# Netscape HTTP Cookie File"]
    for c in jar:
        if "bilibili" not in c.domain:
            continue
        lines.append("\t".join([
            c.domain, "TRUE", c.path,
            "TRUE" if c.secure else "FALSE",
            str(int(c.expires or 0)), c.name, c.value,
        ]))
    open(COOKIE_FILE, "w").write("\n".join(lines) + "\n")
    os.chmod(COOKIE_FILE, 0o600)
    return len(lines) - 1


def main():
    jar = http.cookiejar.CookieJar()
    opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))

    d = _get("https://passport.bilibili.com/x/passport-login/web/qrcode/generate", opener)
    if d.get("code") != 0:
        print("生成二维码失败:", d)
        return 1
    url = d["data"]["url"]
    key = d["data"]["qrcode_key"]

    segno.make(url, error="m").save(QR_PNG, scale=8, border=2)
    print("二维码:", os.path.normpath(QR_PNG))
    print("也可以用 B 站 App 扫这个链接:", url)

    deadline = time.time() + 180
    last = None
    while time.time() < deadline:
        try:
            r = _get("https://passport.bilibili.com/x/passport-login/web/qrcode/poll?qrcode_key=" + key, opener)
        except Exception as e:
            print("轮询出错:", e)
            time.sleep(3)
            continue
        code = (r.get("data") or {}).get("code")
        if code == 0:
            n = save_cookies(jar)
            print("登录成功，已保存 %d 条 cookie -> %s" % (n, COOKIE_FILE))
            return 0
        if code == 86038:
            print("二维码过期了，重跑一次")
            return 2
        msg = {86101: "等待扫码", 86090: "已扫码，请在手机上点确认"}.get(code, str(code))
        if msg != last:
            print(msg)
            last = msg
        time.sleep(2)
    print("超时，没扫上")
    return 3


if __name__ == "__main__":
    sys.exit(main())
