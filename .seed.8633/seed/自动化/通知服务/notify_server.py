#!/usr/bin/env python3
# 给副机用的通知入口：副机 curl 过来，主机在本机通知栏弹一条
#
#   POST /notify   header: X-Token: <~/.mxy/notify-token>
#   body: 表单 title=..&body=..&vibrate=0,200&prio=high&icon=remote-alert
#   GET  /         健康检查（返回 mxy notify server）
#
# 端口 8788，监听 0.0.0.0（只该从 Tailscale 网段进来；有 token 挡着）
# 日志 ~/.mxy/notify-server.log

import os
import re
import subprocess
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

TOKF = os.path.expanduser("~/.mxy/notify-token")
LOG = os.path.expanduser("~/.mxy/notify-server.log")
PORT = 8788


def log(msg):
    try:
        with open(LOG, "a") as f:
            f.write(time.strftime("[%Y-%m-%d %H:%M:%S] ") + msg + "\n")
    except Exception:
        pass


def token():
    try:
        with open(TOKF) as f:
            return f.read().strip()
    except Exception:
        return ""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _send(self, code, msg):
        b = msg.encode()
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        self._send(200, "mxy notify server\n")

    def do_POST(self):
        path = self.path.split("?")[0]
        if path != "/notify":
            return self._send(404, "not found\n")
        want = token()
        if not want or self.headers.get("X-Token", "") != want:
            log("bad token from %s" % self.client_address[0])
            return self._send(403, "bad token\n")
        try:
            n = int(self.headers.get("Content-Length", 0) or 0)
        except ValueError:
            n = 0
        raw = self.rfile.read(min(n, 4096)) if n else b""
        q = urllib.parse.parse_qs(raw.decode("utf-8", "replace"))

        def get(k, d=""):
            return (q.get(k) or [d])[0]

        title = get("title", "通知").strip()[:80] or "通知"
        body = get("body", "").strip()[:300]
        vib = get("vibrate", "0,200")
        if not re.fullmatch(r"[0-9,]{1,30}", vib):
            vib = "0,200"
        prio = get("prio", "high")
        if prio not in ("high", "max", "default", "low", "min"):
            prio = "high"
        icon = get("icon", "remote-alert")
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,30}", icon):
            icon = "remote-alert"
        try:
            rc = subprocess.run(
                ["termux-notification", "-t", title, "-c", body, "-i", icon,
                 "--channel", "mxy", "--vibrate", vib, "--priority", prio],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
            ).returncode
        except Exception as e:
            log("run error %r" % e)
            rc = -1
        log("notify rc=%s title=%s" % (rc, title))
        self._send(200 if rc == 0 else 500, "ok\n" if rc == 0 else "fail\n")


if __name__ == "__main__":
    srv = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    log("listen %d" % PORT)
    srv.serve_forever()
