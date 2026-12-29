#!/usr/bin/env python3
# 换手机下载用的静态文件服务。只读，不写盘。
# 启动：python3 server.py [端口，默认8000]
# 目录：同目录下 包/
import http.server, socketserver, os, sys, urllib.parse

BASE = os.path.dirname(os.path.abspath(__file__))
PKG = os.path.join(BASE, "包")
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8000

NOTE = """
# 新手机安装步骤
1. 浏览器点 termux.apk、termux-api.apk 下载安装
2. 浏览器点 mxy-c-8.4.47.sh 下载（存到 Download）
3. 打开 Termux，粘贴下面两行：
   termux-setup-storage
   bash /sdcard/Download/mxy-c-8.4.47.sh
4. 要主机 SSH 连进来，先点 ssh装机.sh 下载，再粘一行：
   bash /sdcard/Download/ssh装机.sh
"""


class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=PKG, **k)

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.log_date_time_string(), fmt % args))

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path in ("/", "/index.html"):
            host = self.headers.get("Host", "127.0.0.1:%d" % PORT)
            rows = []
            if os.path.isdir(PKG):
                for f in sorted(os.listdir(PKG)):
                    p = os.path.join(PKG, f)
                    if os.path.isfile(p):
                        mb = os.path.getsize(p) / 1048576.0
                        link = "/" + urllib.parse.quote(f)
                        rows.append(
                            '<a href="%s" style="display:block;padding:14px 16px;'
                            'margin:8px 0;background:#1b2438;color:#e8eefc;'
                            'border-radius:10px;text-decoration:none;font-size:16px">'
                            '%s <span style="color:#8fa3c7;font-size:13px">%.1f MB</span></a>'
                            % (link, f, mb)
                        )
            body = (
                '<!doctype html><meta charset="utf-8">'
                '<meta name="viewport" content="width=device-width,initial-scale=1">'
                '<title>换手机文件</title>'
                '<body style="margin:0;padding:16px;background:#0d1220;color:#e8eefc;'
                'font-family:sans-serif">'
                '<h2>换手机文件</h2>'
                '<div style="color:#8fa3c7;font-size:13px">点名字下载。'
                '进 Termux 后可用的命令在页面底部。</div>'
                + "".join(rows)
                + '<pre style="white-space:pre-wrap;background:#111a2b;padding:12px;'
                'border-radius:10px;font-size:13px;color:#cfe0ff">'
                + NOTE.format(host=host)
                + "</pre></body>"
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(html_safe(body))))
            self.end_headers()
            self.wfile.write(body)
            return
        return super().do_GET()

    def end_headers(self):
        self.send_header("Accept-Ranges", "bytes")
        super().end_headers()


def html_safe(b):
    return b


class S(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


if __name__ == "__main__":
    print("serving %s on 0.0.0.0:%d" % (PKG, PORT), flush=True)
    S(("0.0.0.0", PORT), H).serve_forever()
