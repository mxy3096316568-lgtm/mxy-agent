#!/usr/bin/env python3
# 从 TapTap 极速版的 WebView 缓存里找出某个游戏的真实资源网址
#
# 用法：
#   python3 自动化/taptap/找地址.py <appId 或 任意 TapTap 链接>
#   python3 自动化/taptap/找地址.py 1083767
#   python3 自动化/taptap/找地址.py https://lite.taptap.cn/game-detail/1083767
#
# 前提：这个游戏在 TapTap 极速版里**至少打开过一次**（缓存里有记录）。
#       没有 root 的话，先把整个 Cache_Data 目录拷到工作区，用 --cache 指定：
#       python3 自动化/taptap/找地址.py 1083767 --cache 03-临时/Cache_Data
#
# 原理：h5 小游戏资源都在 ma-h5-al.tapimg.com/h/<日期>/<id>/<hash>/ 下。
#       缓存条目里留着完整 URL，按前缀分组后逐个抓 index.html，
#       用页面的 <title> 和 TapTap 上的游戏名比对，命中即目标。
#
# 输出最后一行：可用的入口 URL。失败退出码 1。

import collections
import json
import os
import re
import sys
import urllib.request

DEFAULT_CACHE = ("/data/data/com.taptap.lite/cache/webview_h5_game/"
                 "Default/HTTP Cache/Cache_Data")
UA = {"User-Agent": "Mozilla/5.0 (Linux; Android 13) AppleWebKit/537.36 "
                    "Chrome/120 Mobile Safari/537.36",
      "X-UA": "V=1&PN=WebApp&LANG=zh_CN&VN_CODE=102&LOC=CN&PLT=PC&DS=Android"}

PAT_PREFIX = re.compile(
    r"https://ma-h5-al\.tapimg\.com/h/\d{8}/\d+/[0-9a-f]{16,64}/")
PAT_APPID = re.compile(r"(\d{5,9})")


def http(url, timeout=25):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def app_id_of(arg):
    """从链接或裸数字里取 appId"""
    if arg.isdigit():
        return arg
    m = re.search(r"/(?:app|game-detail|miniapp)/(\d{5,9})", arg)
    if m:
        return m.group(1)
    m = PAT_APPID.search(arg)
    return m.group(1) if m else None


def game_title(app_id):
    """拿 TapTap 上的游戏名（用于和网页 <title> 比对）"""
    url = ("https://www.taptap.cn/webapiv2/app/v4/detail?id=%s" % app_id)
    try:
        d = json.loads(http(url))["data"]
        return (d.get("title") or "").strip()
    except Exception:
        return ""


def scan_cache(cache_dir):
    """返回 {URL前缀: 缓存条目数}"""
    cnt = collections.Counter()
    for root, _, files in os.walk(cache_dir):
        for f in files:
            p = os.path.join(root, f)
            try:
                if os.path.getsize(p) > 4 * 1024 * 1024:
                    continue
                b = open(p, "rb").read()
            except Exception:
                continue
            for m in PAT_PREFIX.finditer(b.decode("latin-1")):
                cnt[m.group(0)] += 1
    return cnt


NOISE = re.compile(r"(TapTap|极速版|官方版|手机版|正版|测试版|小游戏|游戏|版)")
PUNCT = re.compile(r"[\s·・:：\-—_/|\\()（）【】\[\]]+")


def loose_match(a, b, threshold=0.8):
    """标题模糊比对：TapTap 名和网页标题常差一两个字（如「公路之王开车养家」vs「公路之王养家版」）"""
    def norm(s):
        return PUNCT.sub("", NOISE.sub("", s or ""))
    x, y = norm(a), norm(b)
    if not x or not y:
        return False
    # 带序号的不同游戏（消消乐 vs 消消乐2）不能算同一个
    if (re.findall(r"\d+", a or "") or [""])[0] != (re.findall(r"\d+", b or "") or [""])[0]:
        return False
    if x in y or y in x:
        return True
    sa, sb = set(x), set(y)
    return len(sa & sb) / min(len(sa), len(sb)) >= threshold


def page_title(prefix):
    """抓该候选的 index.html，取出 <title> 和 meta description"""
    try:
        h = http(prefix + "index.html").decode("utf-8", "replace")
    except Exception:
        return None, None
    t = re.search(r"<title[^>]*>(.*?)</title>", h, re.S | re.I)
    d = re.search(r'name="description"\s+content="([^"]*)"', h, re.I)
    return (t.group(1).strip() if t else ""), (d.group(1).strip() if d else "")


def main():
    args = [a for a in sys.argv[1:]]
    if not args:
        print(__doc__ or "用法: 找地址.py <appId 或 链接> [--cache 目录]")
        return 1

    cache_dir = DEFAULT_CACHE
    if "--cache" in args:
        i = args.index("--cache")
        cache_dir = args[i + 1]
        del args[i:i + 2]

    app_id = app_id_of(args[0])
    if not app_id:
        print("✗ 认不出 appId：%s" % args[0])
        return 1
    print("appId = %s" % app_id)

    title = game_title(app_id)
    print("游戏名 = %s" % (title or "(接口没给)"))

    if not os.path.isdir(cache_dir):
        print("✗ 缓存目录不存在：%s" % cache_dir)
        print("  这个游戏还没在 TapTap 极速版里打开过，或者没 root。")
        return 1

    cands = scan_cache(cache_dir)
    if not cands:
        print("✗ 缓存里没有任何 ma-h5-al 资源记录")
        return 1
    print("缓存里有 %d 个候选站点，逐个比对标题…" % len(cands))

    hit = None
    for prefix, n in cands.most_common():
        pt, desc = page_title(prefix)
        if pt is None:
            continue
        flag = ""
        if title and loose_match(title, pt):
            flag = "  ← 命中"
            hit = prefix
        print("  %-4d %-34s %s%s" % (n, (pt or "?")[:34], prefix, flag))
        if hit:
            break

    if not hit:
        print("\n✗ 没匹配到标题。缓存里的候选是：")
        for prefix, n in cands.most_common():
            print("    %-4d %s" % (n, prefix))
        print("\n  可能原因：")
        print("   1) 这个游戏还没在 TapTap 极速版里打开过")
        print("   2) 缓存被别的游戏覆盖了（WebView 缓存是轮换的）")
        print("  解决：在手机上打开一次那个游戏，立刻重跑；")
        print("        或用 --url 直接指定已知入口地址。")
        return 1

    print("\n入口：%sindex.html" % hit)
    print("\n下一步：python3 自动化/taptap/crawl.py '%sindex.html' 03-临时/site" % hit)
    return 0


if __name__ == "__main__":
    sys.exit(main())
