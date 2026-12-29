#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
MXY 本地面板 —— 模块化框架（纯标准库，零依赖）

用法:
    python3 自动化/面板/panel.py [端口]      前台跑，默认 8080
    bash 自动化/面板/启动.sh                 后台常驻
    bash 自动化/面板/启动.sh stop

加一个应用，不用改这个文件:
    在 应用/ 下建目录，比如 应用/磁盘/ :
        应用/磁盘/meta.py
            NAME = "磁盘"          # 卡片标题
            ICON = "💾"            # 卡片图标（emoji 或一段 SVG）
            DESC = "看看还剩多少"   # 卡片副标题
            def 摘要(): return "剩 12G"        # 可选，卡片上的实时小字
        应用/磁盘/api.py
            ROUTES = {"容量": 容量}             # 前端 fetch /api/磁盘/容量
            def 容量(q): return {"free": "12G"}
        应用/磁盘/页.html
            页面片段（不用写 <html>/<head>，框架套外壳）
            里面可以直接调 api("容量")

主页自动长出卡片，点进去加载 页.html。页面里的 <script> 会执行。
meta.py 里没写 摘要 时，会找 api.py 里的 摘要()。

结构:
    自动化/面板/
      panel.py        框架本体（路由 / 静态 / 应用扫描）
      应用/            一个目录 = 一个界面
      static/          主页 + 图标 + manifest
"""

import importlib.util
import email
import json
import os
import re
import socket
import subprocess
import sys
import secrets
import threading
import time
import traceback
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.abspath(__file__))
STATIC = os.path.join(ROOT, "static")
APPS_DIR = os.path.join(ROOT, "应用")

MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".webp": "image/webp",
    ".ico": "image/x-icon",
    ".woff2": "font/woff2",
    ".txt": "text/plain; charset=utf-8",
}

APPS = {}

# 9.1.17（D-03）：CSRF 防护。绑定 127.0.0.1 挡不住「手机浏览器里任意网页向本机
# 发 form 提交」，所以要两样东西：
#   1) Origin / Referer 必须是本机这个端口（跨站页面带不上）
#   2) 前端页从 <meta name="mxy-token"> 读一枚启动随机 token，
#      POST 时以 X-MXY-Token 头带上（跨站页面读不到同源页面的 meta）
TOKEN = secrets.token_hex(16)
TOKEN_META = "__MXY_TOKEN__"


# ══════════ 1. 应用发现：扫描 应用/ 目录，加载 meta.py / api.py ══════════

def _加载(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise ImportError("加载不了 " + path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def 扫描应用():
    """把 应用/* 扫成 {id: {...}}。任何一个应用出错不影响别的。"""
    global APPS
    out = {}
    if os.path.isdir(APPS_DIR):
        for aid in sorted(os.listdir(APPS_DIR)):
            d = os.path.join(APPS_DIR, aid)
            if not os.path.isdir(d) or aid.startswith("."):
                continue
            app = {"id": aid, "name": aid, "icon": "🧩", "desc": "",
                   "routes": {}, "post": {}, "page": None, "摘要": None,
                   "错误": None, "推送忽略": (), "推送签名": None, "顺序": 0,
                   "从属": ""}
            try:
                for fn in ("meta.py", "元信息.py"):
                    p = os.path.join(d, fn)
                    if os.path.isfile(p):
                        m = _加载(p, "meta_" + aid)
                        app["name"] = getattr(m, "NAME", aid)
                        app["icon"] = getattr(m, "ICON", "🧩")
                        app["desc"] = getattr(m, "DESC", "")
                        app["摘要"] = getattr(m, "摘要", None)
                        app["顺序"] = getattr(m, "顺序", 0)
                        # 挂在哪个底栏格下面（比如早报 从属 = "资讯"）：壳靠它决定
                        # 归属哪一格、进不进「更多」页，不用在 JS 里再抄一张表
                        app["从属"] = getattr(m, "从属", "") or ""
                        app["推送忽略"] = tuple(
                            getattr(m, "推送忽略", ()) or ())
                        app["推送签名"] = getattr(m, "推送签名", None)
                        break
                for fn in ("api.py", "接口.py"):
                    p = os.path.join(d, fn)
                    if os.path.isfile(p):
                        m = _加载(p, "api_" + aid)
                        r = getattr(m, "ROUTES", None)
                        if isinstance(r, dict):
                            app["routes"] = r
                        elif hasattr(m, "handle"):
                            app["routes"] = {"": m.handle}
                        # 提交接口（POST）。写成 post() 或 POSTS 都认
                        rp = getattr(m, "POSTS", None) or getattr(m, "POST", None)
                        if isinstance(rp, dict):
                            app["post"] = rp
                        if app["摘要"] is None:
                            app["摘要"] = getattr(m, "摘要", None)
                        if not app.get("推送忽略"):
                            app["推送忽略"] = tuple(
                                getattr(m, "推送忽略", ()) or ())
                        if not app.get("推送签名"):
                            app["推送签名"] = getattr(m, "推送签名", None)
                        break
            except Exception:
                app["错误"] = traceback.format_exc(limit=3)
            for fn in ("页.html", "page.html"):
                p = os.path.join(d, fn)
                if os.path.isfile(p):
                    app["page"] = p
                    break
            out[aid] = app
    _摘要缓存.clear()
    # meta.py 里写了 顺序 = 数字 的按数字排（小的在前），没写的保持原来的字母序排前面
    APPS = dict(sorted(out.items(), key=lambda kv: kv[1].get("顺序", 0)))
    return APPS


def 应用清单():
    """卡片清单。GET /api/_apps 和主页的实时推送共用这一份。"""
    return {"应用": [{
        "id": a["id"], "name": a["name"], "icon": a["icon"],
        "desc": a["desc"], "摘要": _摘要(a), "错误": a["错误"],
        "从属": a.get("从属", ""),
        "接口": list(a["routes"]), "有页面": bool(a["page"]),
    } for a in APPS.values()]}


def _算摘要(f):
    try:
        return str(f())
    except Exception:
        return ""


# ══════════ 2. 清单与摘要缓存（先给旧值，后台线程刷） ══════════

# 摘要缓存：卡片的实时小字（「余 22.3% · 10034 积分」这种）要读 5MB 用量账本，
# 算一次 0.4 秒。以前每次 /api/_apps 都同步算，闲置 30 秒后重新启动 App
# 首屏就得等 0.9 秒。现在一律「先给旧值，顺手丢后台刷」：
#   有缓存 → 立刻返回上次的值（距上次刷新超 5 秒就开个线程重算）
#   没缓存（刚启动）→ 只有这一次同步算
_摘要缓存 = {}


def _摘要(app):
    f = app.get("摘要")
    if not callable(f):
        return ""
    aid = app.get("id", "")
    now = time.time()
    e = _摘要缓存.get(aid)
    if e is None:
        v = _算摘要(f)
        _摘要缓存[aid] = {"t": now, "刷": now, "值": v}
        return v
    if now - e["刷"] >= 5:
        e["刷"] = now

        def 后台():
            try:
                e["值"] = _算摘要(f)
                e["t"] = time.time()
            except Exception:
                pass

        threading.Thread(target=后台, daemon=True).start()
    return e["值"]


# ══════════ 3. HTTP 处理：静态页 / 应用接口 / SSE 推送 ══════════

class Handler(BaseHTTPRequestHandler):
    server_version = "MXYPanel"
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *a):
        pass

    def _send(self, body, ctype, code=200):
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def _json(self, data, code=200):
        self._send(json.dumps(data, ensure_ascii=False, default=str),
                   "application/json; charset=utf-8", code)

    def _file(self, fp):
        ext = os.path.splitext(fp)[1].lower()
        try:
            with open(fp, "rb") as f:
                data = f.read()
            # 9.1.17（D-03）：页面里的 __MXY_TOKEN__ 占位换成启动随机 token。
            # 只有同源页面能读到自己的 meta，跨站页面读不到。
            if ext == ".html":
                data = data.replace(TOKEN_META.encode(), TOKEN.encode())
            return self._send(data, MIME.get(ext, "application/octet-stream"))
        except Exception:
            return self._send("读不了这个文件", "text/plain; charset=utf-8", 500)

    def _sse(self, rest, q):
        """实时推送（Server-Sent Events）。地址 /sse/<应用>/<函数>?间隔=1

        和定时轮询的区别：
          轮询 —— 浏览器每 N 秒来问一次，没变化也问，问一次耗一次电
          推送 —— 服务端自己算，**只有结果变了才发**，没变化一个字节都不发

        所以页面可以放心用 1 秒：真正决定省不省电的是「发不发」，
        而不是「多久算一次」（算一次本机只要几百微秒）。
        """
        aid, _, sub = rest.partition("/")
        app = APPS.get(aid)
        fn = app["routes"].get(sub) if app else None
        if fn is None:
            return self._json({"错误": "没有这个实时接口：" + rest,
                               "可用": list(app["routes"]) if app else []}, 404)
        try:
            # 支持小数：0.5 = 每半秒算一次。
            间隔 = max(0.3, min(float(q.get("间隔", "1")), 60))
        except Exception:
            间隔 = 1.0

        # 「有没有变化」拿什么比？
        #  json 里那些每轮都在跳的小数（电流、负载、时间戳）会让人以为
        #  数据一直在变，其实屏幕上看不出区别。所以应用可以用
        #  meta.py 的 推送签名(d) 返回一个「按显示精度归一化」的对象，
        #  只比它 —— 显示不变就不推，真正省电。
        签名 = app.get("推送签名")
        忽略 = app.get("推送忽略") or ()

        def 归一(d):
            if not isinstance(d, dict):
                return d
            if callable(签名):
                try:
                    return 签名(d)
                except Exception:
                    return d
            if 忽略:
                return {k: v for k, v in d.items() if k not in 忽略}
            return d

        return self._sse循环(lambda: fn({}), 间隔, 归一)

    def _sse循环(self, fn, 间隔, 归一=None):
        """通用 SSE 循环：每 间隔 秒算一次 fn()，只有归一结果变了才发。

        fn 抛异常也照样推（推一个 {"错误": ...}），页面能直接显示原因。
        """
        self.close_connection = True
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache, no-store")
        self.send_header("Connection", "close")
        self.end_headers()

        def 发(txt):
            self.wfile.write(txt.encode("utf-8"))
            self.wfile.flush()

        try:
            发("retry: 1000\n\n")
            上次 = None
            心跳 = 0.0
            while True:
                try:
                    data = fn()
                except Exception as e:
                    data = {"错误": str(e)}
                s = json.dumps(data, ensure_ascii=False, sort_keys=True, default=str)
                比 = s
                if 归一:
                    try:
                        比 = json.dumps(归一(data), ensure_ascii=False,
                                        sort_keys=True, default=str)
                    except Exception:
                        比 = s
                if 比 != 上次:
                    发("data: " + s + "\n\n")
                    上次 = 比
                    心跳 = time.time()
                elif time.time() - 心跳 > 15:
                    # 空注释行。只为探测「浏览器还在不在」——
                    # 不发的话对端早断了也察觉不到，线程会一直挂着。
                    发(": 在\n\n")
                    心跳 = time.time()
                time.sleep(间隔)
        except (BrokenPipeError, ConnectionResetError, OSError):
            return           # 浏览器关了页面，安静退出

    # ---------------- POST / 上传 ----------------
    MAX_BODY = 64 * 1024 * 1024      # 一次最多收 64M，防止把内存吃爆

    def _读body(self):
        try:
            n = int(self.headers.get("Content-Length") or 0)
        except Exception:
            n = 0
        if n <= 0:
            return b""
        if n > self.MAX_BODY:
            raise ValueError("太大了（%d 字节），一次最多 %d" % (n, self.MAX_BODY))
        return self.rfile.read(n)

    @staticmethod
    def _解multipart(ctype, body):
        """返回 (字段dict, 文件list)。文件是 (字段名, 文件名, bytes)。

        不交给 email 库解析：它按 ascii 读头，中文表单名 / 中文文件名会被
        啃成 '??????' 救不回来。这里直接在字节上切，参数名按 utf-8 解码。
        """
        字段, 文件 = {}, []
        m = re.search(r'boundary="?([^";,]+)"?', ctype)
        if not m:
            return 字段, 文件
        边界 = b"--" + m.group(1).strip().encode("utf-8", "replace")
        for 块 in body.split(边界):
            if not 块 or 块 in (b"--\r\n", b"--"):
                continue
            块 = 块.lstrip(b"\r\n")
            if not 块:
                continue
            头, _, 内容 = 块.partition(b"\r\n\r\n")
            if not 内容 and b"\r\n\r\n" not in 块:
                continue
            if 内容.endswith(b"\r\n"):
                内容 = 内容[:-2]
            头s = 头.decode("utf-8", "replace")
            if "form-data" not in 头s.lower():
                continue
            nm = re.search(r'name="([^"]*)"', 头s)
            fm = re.search(r'filename="([^"]*)"', 头s)
            字段名 = nm.group(1) if nm else ""
            if fm is None:
                try:
                    字段[字段名] = 内容.decode("utf-8")
                except Exception:
                    字段[字段名] = 内容.decode("utf-8", "replace")
            else:
                文件.append((字段名, os.path.basename(fm.group(1)) or "文件", 内容))
        return 字段, 文件

    def _来源可信(self):
        """CSRF 第一道：Origin（没有就看 Referer）必须是本机这个端口。
        跨站页面发起的请求，浏览器一定会带它自己的 Origin，这里直接 403。
        两个头都没有（curl 手敲）→ 也算不通过，宁可让本地脚本自己带头。"""
        o = self.headers.get("Origin") or self.headers.get("Referer") or ""
        if not o:
            return False
        u = urllib.parse.urlsplit(o)
        if u.scheme != "http":
            return False
        host = self.headers.get("Host") or ""
        if host and u.netloc != host:
            return False
        if u.hostname not in ("127.0.0.1", "localhost", "::1"):
            return False
        return True

    def _token对(self):
        """CSRF 第二道：X-MXY-Token 头 == 启动时生成的随机串"""
        t = self.headers.get("X-MXY-Token") or ""
        return bool(t) and secrets.compare_digest(t, TOKEN)

    def do_POST(self):
        # 9.1.17（D-03）：两道 CSRF 闸，顺序不能反 —— 来源先判，再看 token
        if not self._来源可信():
            return self._json({"错误": "拒绝：Origin/Referer 不是本机面板"}, 403)
        if not self._token对():
            return self._json({"错误": "拒绝：缺 X-MXY-Token 或值不对"}, 403)
        u = urllib.parse.urlsplit(self.path)
        path = urllib.parse.unquote(u.path)
        q = {k: v[0] for k, v in
             urllib.parse.parse_qs(u.query, keep_blank_values=True).items()}
        文件 = []
        try:
            body = self._读body()
        except ValueError as e:
            return self._json({"错误": str(e)}, 413)
        ctype = self.headers.get("Content-Type") or ""
        try:
            if ctype.startswith("multipart/form-data"):
                字段, 文件 = self._解multipart(ctype, body)
                q.update(字段)
            elif ctype.startswith("application/json"):
                q.update(json.loads(body.decode("utf-8") or "{}"))
            elif body:
                q.update({k: v[0] for k, v in
                          urllib.parse.parse_qs(body.decode("utf-8", "replace"),
                                                keep_blank_values=True).items()})
        except Exception as e:
            return self._json({"错误": "表单解析失败：" + str(e)}, 400)

        if path == "/api/_reload":
            扫描应用()
            return self._json({"ok": True, "应用": len(APPS)})

        if path.startswith("/api/"):
            aid, _, sub = path[5:].partition("/")
            app = APPS.get(aid)
            if not app:
                return self._json({"错误": "没有这个应用：" + aid}, 404)
            fn = app.get("post", {}).get(sub)
            if fn is None:
                return self._json({"错误": "没有这个提交接口：" + sub,
                                   "可用": list(app.get("post", {}))}, 404)
            try:
                return self._json(fn(q, 文件))
            except Exception as e:
                traceback.print_exc()
                return self._json({"错误": str(e)}, 500)

        return self._json({"错误": "不认识的提交地址：" + path}, 404)

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        path = urllib.parse.unquote(u.path)
        q = {k: v[0] for k, v in
             urllib.parse.parse_qs(u.query, keep_blank_values=True).items()}

        # ---- 应用清单 ----
        if path == "/api/_apps":
            return self._json(应用清单())

        # ---- 跳回 Termux（手机 AI 键 → 面板 → 这里回终端）----
        if path == "/api/_termux":
            return self._json(_打开termux())
        if path == "/api/_reload":
            扫描应用()
            return self._json({"ok": True, "应用": len(APPS)})

        # ---- 实时推送 ----
        # /sse（无应用）= 主页卡片，摘要那行小字会自己变
        if path in ("/sse", "/sse/"):
            try:
                间隔 = max(1.0, min(float(q.get("间隔", "2")), 60))
            except Exception:
                间隔 = 2.0
            return self._sse循环(应用清单, 间隔,
                                 lambda d: json.dumps(d, ensure_ascii=False,
                                                      sort_keys=True))
        if path.startswith("/sse/"):
            return self._sse(path[5:], q)

        # ---- 应用接口 ----
        if path.startswith("/api/"):
            aid, _, sub = path[5:].partition("/")
            app = APPS.get(aid)
            if not app:
                return self._json({"错误": "没有这个应用：" + aid}, 404)
            fn = app["routes"].get(sub)
            if fn is None:
                return self._json({"错误": "没有这个接口：" + (sub or "(默认)"),
                                   "可用": list(app["routes"])}, 404)
            try:
                return self._json(fn(q))
            except Exception as e:
                return self._json({"错误": str(e),
                                   "详情": traceback.format_exc(limit=4)}, 500)

        # ---- 应用页面 ----
        if path.startswith("/app/"):
            aid = path[5:]
            app = APPS.get(aid)
            if not app or not app["page"]:
                return self._send("没有这个页面", "text/plain; charset=utf-8", 404)
            return self._file(app["page"])

        # ---- 应用自带资源（图片之类）: /a/<应用>/<文件名> ----
        if path.startswith("/a/"):
            aid, _, rest = path[3:].partition("/")
            base = os.path.normpath(os.path.join(APPS_DIR, aid))
            fp = os.path.normpath(os.path.join(base, rest)) if rest else ""
            if (not fp or not fp.startswith(base + os.sep)
                    or not os.path.isfile(fp)):
                return self._send("没有", "text/plain; charset=utf-8", 404)
            return self._file(fp)

        # ---- 静态文件 ----
        if path == "/":
            path = "/index.html"
        fp = os.path.normpath(os.path.join(STATIC, path.lstrip("/")))
        if not fp.startswith(STATIC + os.sep) or not os.path.isfile(fp):
            return self._send("404 没有这个文件", "text/plain; charset=utf-8", 404)
        return self._file(fp)


# ══════════ 4. 杂项（调 Termux / 局域网 IP） ══════════

def _打开termux():
    """把 Termux 拉回前台。面板跑在 Termux 里，用户从浏览器点一下就回终端。

    实测（本机 Android 14 / SDK 37）：
      am start -n com.termux/com.termux.app.TermuxActivity
    从 Termux 自己调会报 SecurityException（uid 不对），但带上 --user 0 之后
    就是提示 "its current task has been brought to the front"，任务真被拉到前台。
    所以不判断返回码、不读 stdout 里的 Error，直接当成功；真失败也没法补救，
    页面上给出提示让用户点手机返回键。
    """
    cmds = [
        ["/system/bin/am", "start", "--user", "0",
         "-n", "com.termux/com.termux.app.TermuxActivity"],
        ["am", "start", "--user", "0",
         "-n", "com.termux/com.termux.app.TermuxActivity"],
    ]
    for c in cmds:
        try:
            r = subprocess.run(c, capture_output=True, text=True, timeout=5)
            if r.returncode == 0:
                return {"ok": True}
        except Exception:
            continue
    return {"ok": False, "错误": "am 调用失败，手动切回 Termux 吧"}


def 局域网IP():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(0.3)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return ""


# ══════════ 5. 启动 ══════════

def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8080
    扫描应用()
    # 热身：先把应用模块导入 + 摘要() 跑一遍，别让第一次 /api/_apps 等 2 秒
    try:
        应用清单()
    except Exception:
        pass
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    print(f"\n  MXY 面板 已启动")
    print(f"  本机   http://127.0.0.1:{port}")
    ip = 局域网IP()
    if ip:
        print(f"  局域网 http://{ip}:{port}（现在只监听本机，这个打不开）")
    print(f"  应用 {len(APPS)} 个：" + "、".join(
        f'{a["name"]}({len(a["routes"])}接口)' for a in APPS.values()))
    if any(a["错误"] for a in APPS.values()):
        print("  ⚠ 有应用加载出错，看 /api/_apps 里的「错误」")
    print("  Ctrl+C 停止\n")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n  已停止")
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
