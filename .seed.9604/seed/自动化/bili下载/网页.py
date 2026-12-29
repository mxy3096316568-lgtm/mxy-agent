#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
B 站下载小网页。手机浏览器打开 http://127.0.0.1:8099
  - 粘贴链接（收藏夹 / 单视频 / 合集）
  - 选保存文件夹
  - 点下载，页面看进度
用法: nohup python3 自动化/bili下载/网页.py > 03-临时/bili网页.log 2>&1 &
"""
import json
import os
import re
import subprocess
import sys
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
DL = os.path.join(HERE, "下载.py")
PORT = 8099

PRESET_DIRS = [
    "/sdcard/MXY/04-成品/bilibili",
    "/storage/emulated/0/MXY/04-成品/bilibili",
]

TASKS = {}   # id -> {proc, log, out, url, start, name}


def preset_dirs():
    dirs = list(PRESET_DIRS)
    extra = "/sdcard/MXY/自动化/bili下载/目录清单.txt"
    if os.path.exists(extra):
        for line in open(extra, encoding="utf-8"):
            line = line.strip()
            if line and line not in dirs:
                dirs.append(line)
    return dirs


def clean_dir(d):
    """只允许写这几个地方之外的路径也放行，但必须绝对路径、不含 .."""
    d = os.path.abspath(d)
    if ".." in d:
        raise ValueError("目录不合法")
    return d


def start_task(url, out, limit=""):
    tid = uuid.uuid4().hex[:8]
    os.makedirs(out, exist_ok=True)
    cmd = [sys.executable, DL, url, out]
    if limit:
        cmd.append(str(limit))
    logf = open(os.path.join(HERE, "%s.log" % tid), "wb")
    p = subprocess.Popen(cmd, stdout=logf, stderr=subprocess.STDOUT, cwd="/sdcard/MXY")
    TASKS[tid] = {"proc": p, "log": logf.name, "out": out, "url": url, "start": time.time()}
    return tid


PAGE = """<!doctype html>
<html lang="zh"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>B站下载</title>
<style>
body{background:#12141a;color:#e6e6e6;font-family:system-ui;padding:16px;max-width:640px;margin:auto}
h1{font-size:19px;margin:4px 0 14px}
label{display:block;font-size:13px;color:#8b93a1;margin:14px 0 6px}
input,select,button{width:100%;box-sizing:border-box;padding:12px;border-radius:9px;
border:1px solid #2a2f3a;background:#1b1f27;color:#e6e6e6;font-size:15px}
button{background:#00a1d6;border:0;color:#fff;font-weight:600;margin-top:16px}
button:active{opacity:.7}
pre{background:#0d0f14;border-radius:9px;padding:11px;font-size:12px;line-height:1.55;
white-space:pre-wrap;word-break:break-all;max-height:46vh;overflow:auto;margin-top:14px}
.hint{font-size:12px;color:#6f7787;margin-top:8px}
</style></head><body>
<h1>B 站下载</h1>
<label>我的收藏夹（选一个）</label>
<select id="fav" onchange="pick()"><option value="">— 下面贴链接 —</option></select>
<label>链接（收藏夹 / 单个视频 / 合集）</label>
<input id="url" placeholder="https://space.bilibili.com/…/favlist?fid=…">
<label>保存到</label>
<select id="dir"></select>
<label>最多下几个（留空 = 全下）</label>
<input id="lim" placeholder="例如 10">
<button onclick="go()">开始下载</button>
<div class="hint">下最高画质。已登录则能下 1080p。</div>
<pre id="log">还没开始</pre>
<script>
async function init(){
  const r=await fetch('/api/dirs'); const d=await r.json();
  document.getElementById('dir').innerHTML=d.dirs.map(x=>`<option>${x}</option>`).join('');
  try{
    const f=await (await fetch('/api/favs')).json();
    document.getElementById('fav').innerHTML='<option value="">— 下面贴链接 —</option>'+
      (f.lists||[]).map(x=>`<option value="${x.url}">${x.title}（${x.count} 个）</option>`).join('');
  }catch(e){}
}
function pick(){
  const v=document.getElementById('fav').value;
  if(v) document.getElementById('url').value=v;
}
async function go(){
  const url=document.getElementById('url').value.trim();
  const dir=document.getElementById('dir').value;
  const lim=document.getElementById('lim').value.trim();
  if(!url){alert('先贴链接');return}
  const r=await fetch('/api/download',{method:'POST',headers:{'Content-Type':'application/json'},
    body:JSON.stringify({url,dir,limit:lim})});
  const j=await r.json();
  if(!j.id){alert(j.msg||'出错了');return}
  document.getElementById('log').textContent='已开始…';
  poll(j.id);
}
async function poll(id){
  const r=await fetch('/api/log?id='+id); const j=await r.json();
  document.getElementById('log').textContent=j.log||'';
  document.getElementById('log').scrollTop=1e6;
  if(!j.done) setTimeout(()=>poll(id),1200);
}
init();
</script></body></html>
"""


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        b = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/":
            return self._send(200, PAGE, "text/html; charset=utf-8")
        if u.path == "/api/dirs":
            return self._send(200, json.dumps({"dirs": preset_dirs()}, ensure_ascii=False))
        if u.path == "/api/favs":
            p = os.path.join(HERE, "收藏夹.json")
            try:
                data = json.load(open(p, encoding="utf-8")).get("lists", [])
            except Exception:
                data = []
            return self._send(200, json.dumps({"lists": data}, ensure_ascii=False))
        if u.path == "/api/log":
            tid = parse_qs(u.query).get("id", [""])[0]
            t = TASKS.get(tid)
            if not t:
                return self._send(404, json.dumps({"msg": "没这个任务"}))
            try:
                log = open(t["log"], encoding="utf-8", errors="ignore").read()
            except Exception:
                log = ""
            done = t["proc"].poll() is not None
            tail = log[-4000:]
            return self._send(200, json.dumps({"log": tail, "done": done}, ensure_ascii=False))
        return self._send(404, "{}")

    def do_POST(self):
        if self.path != "/api/download":
            return self._send(404, "{}")
        n = int(self.headers.get("Content-Length", 0))
        try:
            req = json.loads(self.rfile.read(n).decode("utf-8"))
        except Exception:
            return self._send(400, json.dumps({"msg": "参数读不了"}))
        url = (req.get("url") or "").strip()
        if not re.match(r"^https?://", url):
            return self._send(400, json.dumps({"msg": "链接不对"}, ensure_ascii=False))
        try:
            out = clean_dir(req.get("dir") or PRESET_DIRS[0])
        except Exception as e:
            return self._send(400, json.dumps({"msg": str(e)}, ensure_ascii=False))
        tid = start_task(url, out, req.get("limit") or "")
        return self._send(200, json.dumps({"id": tid}, ensure_ascii=False))


def main():
    # 监听 0.0.0.0：手机自己和同一 wifi 下的电脑/别的手机都能打开
    srv = ThreadingHTTPServer(("0.0.0.0", PORT), H)
    print("网页起来了 http://127.0.0.1:%d" % PORT, flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
