#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
拉取当前登录账号的所有收藏夹，写到 自动化/bili下载/收藏夹.json
用法: python3 自动化/bili下载/收藏夹.py
输出: [{"title":"摩托车","count":119,"fid":"2577065405","url":"https://space.bilibili.com/384744505/favlist?fid=2577065405"}, ...]
"""
import http.cookiejar
import json
import os
import urllib.request

COOKIE = os.path.expanduser("~/.bili_cookie.txt")
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "收藏夹.json")
UA = ("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36")


def api(url, opener):
    req = urllib.request.Request(url, headers={"User-Agent": UA,
                                              "Referer": "https://www.bilibili.com/"})
    return json.loads(opener.open(req, timeout=25).read().decode("utf-8", "ignore"))


def main():
    jar = http.cookiejar.MozillaCookieJar(COOKIE)
    jar.load(ignore_discard=True, ignore_expires=True)
    op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))

    nav = api("https://api.bilibili.com/x/web-interface/nav", op).get("data", {})
    mid = nav.get("mid")
    if not mid:
        print("没登录，先跑 登录.py")
        return 1

    d = api("https://api.bilibili.com/x/v3/fav/folder/created/list-all?up_mid=%s" % mid, op)
    lst = (d.get("data") or {}).get("list") or []
    out = []
    for f in lst:
        if not f.get("media_count"):
            continue
        out.append({
            "title": f["title"],
            "count": f["media_count"],
            "fid": str(f["id"]),
            "url": "https://space.bilibili.com/%s/favlist?fid=%s" % (mid, f["id"]),
        })
    out.sort(key=lambda x: -x["count"])
    json.dump({"mid": mid, "lists": out}, open(OUT, "w", encoding="utf-8"),
              ensure_ascii=False, indent=1)
    print("写了 %d 个收藏夹（共 %d 个视频）-> %s"
          % (len(out), sum(x["count"] for x in out), OUT))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
