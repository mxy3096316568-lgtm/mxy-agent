#!/usr/bin/env python3
# 抓一个纯前端网页游戏整站到本地
# 用法：python3 自动化/taptap/crawl.py <入口URL> <输出目录>
# 例：python3 自动化/taptap/crawl.py https://ma-h5-al.tapimg.com/h/x/y/index.html 03-临时/site
#
# 做法：从 index.html 起，逐层扫 js/css/html 里出现的相对路径资源，全部下载。
# 抓不到的（cloudflare/wasm CDN 等）会打印「缺」清单，不影响单机玩。

import os, re, sys, urllib.parse, urllib.request, collections

UA = {"User-Agent": "Mozilla/5.0 (Linux; Android 13) AppleWebKit/537.36 Chrome/120 Mobile Safari/537.36"}

RES_EXT = (".js", ".mjs", ".css", ".json", ".wasm", ".webp", ".png", ".jpg", ".jpeg",
           ".gif", ".svg", ".mp3", ".ogg", ".wav", ".m4a", ".woff2", ".woff", ".ttf",
           ".ktx2", ".basis", ".glb", ".gltf", ".bin", ".html")

# js 里的引用：import("./x.js") / "x.webp" / new URL(`x.mp3`, ...)
PAT_REF = re.compile(r'''["'`](\.{0,2}/?[A-Za-z0-9_.\-/]*[A-Za-z0-9_\-]\.[A-Za-z0-9]{1,6})["'`]''')
PAT_HTML = re.compile(r'''(?:src|href)\s*=\s*["']([^"']+)["']''')
PAT_CSS = re.compile(r'''url\(\s*["']?([^"')]+)["']?\s*\)''')


def fetch(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def main():
    if len(sys.argv) < 3:
        print(__doc__ if '__doc__' in globals() else "用法: crawl.py <入口URL> <输出目录>")
        return 1
    entry, out = sys.argv[1], sys.argv[2]
    base = entry.rsplit("/", 1)[0] + "/"
    os.makedirs(out, exist_ok=True)

    seen = {}          # 相对路径 -> 字节数 / "ERR"
    todo = ["index.html"]
    tried = set()

    while todo:
        rel = todo.pop()
        if rel in seen:
            continue
        url = base + rel
        try:
            data = fetch(url)
        except Exception as e:
            # 有些资源写在 js 里是相对路径，实际在上一级（如 assets/art/x.webp -> art/x.webp）
            alt = rel.split("/", 1)[1] if "/" in rel else None
            if alt:
                try:
                    data = fetch(base + alt)
                    rel = alt
                    e = None
                except Exception:
                    pass
            if e is not None:
                seen[rel] = "ERR"
                print("缺 %-55s %s" % (rel or "index.html", e))
                continue
        path = os.path.join(out, rel or "index.html")
        os.makedirs(os.path.dirname(path) or out, exist_ok=True)
        open(path, "wb").write(data)
        seen[rel] = len(data)

        if not rel.lower().endswith((".js", ".mjs", ".css", ".html", "")):
            continue
        txt = data.decode("utf-8", "replace")
        refs = set()
        if rel.lower().endswith(".css"):
            refs |= set(PAT_CSS.findall(txt))
        if rel.lower().endswith((".html", "")):
            refs |= set(PAT_HTML.findall(txt))
        refs |= set(PAT_REF.findall(txt))

        here = os.path.dirname(rel)
        for r in refs:
            if not r or r.startswith(("http", "//", "data:", "#", "mailto:", "javascript:")):
                continue
            if not r.lower().endswith(RES_EXT):
                continue
            nxt = os.path.normpath(os.path.join(here, r.split("?")[0].split("#")[0]))
            if nxt.startswith(".."):
                nxt = os.path.basename(nxt)
            if nxt not in seen and nxt not in tried:
                tried.add(nxt)
                todo.append(nxt)

    ok = sum(1 for v in seen.values() if v != "ERR")
    miss = [k for k, v in seen.items() if v == "ERR"]
    total = sum(v for v in seen.values() if v != "ERR")
    print("\n下载完成：%d 个文件，%.1f MB，缺失 %d 个" % (ok, total / 1048576.0, len(miss)))
    if miss:
        print("缺失清单（多数是外部 CDN，不影响）:")
        for m in miss:
            print("  " + m)
    return 0


if __name__ == "__main__":
    sys.exit(main())
