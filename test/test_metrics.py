"""Exercise the installed binary at phone widths with a loopback-only SSE server."""
import json
import os
from pathlib import Path
import re
import signal
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from test_ui import Terminal


class UsageServer(BaseHTTPRequestHandler):
    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        mode = str(req['messages'][-1]['content']).rsplit('\n', 1)[-1]
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.end_headers()
        time.sleep(0.65)
        self.wfile.write(b'data: {"choices":[{"delta":{"content":"ok"}}]}\n\n')
        self.wfile.flush()
        time.sleep(0.35)
        usage = {'prompt_tokens':21500, 'completion_tokens':42}
        if mode == 'zero': usage['prompt_tokens_details'] = {'cached_tokens':0}
        if mode == 'hit': usage['prompt_tokens_details'] = {'cached_tokens':20000}
        self.wfile.write(b'data: '+json.dumps({'choices':[], 'usage':usage}).encode()+b'\n\ndata: [DONE]\n\n')
    def log_message(self, *_): pass


def panel(tty, mode):
    tty.expect({'zero':'未命中 21.5K','hit':'未命中 1.5K','missing':'未命中 —'}[mode])
    for item in ['21.5K/200.0K', '10.8%', 'test-model', '输出 42', {'zero':'缓存命中 0.0%','hit':'缓存命中 93.0%','missing':'缓存命中 —'}[mode], '速度 ', ' tok/s', '首字 ', '归档阈值 196.0K', '窗口 1024K']:
        tty.expect(item)


binary = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as folder, ThreadingHTTPServer(('127.0.0.1',0),UsageServer) as server:
    threading.Thread(target=server.serve_forever,daemon=True).start()
    t=Path(folder); wd=t/'work'; cfg=wd/'配置';cfg.mkdir(parents=True)
    (cfg/'config.txt').write_text(f'WORKSPACE={wd}\nCURL=/usr/bin/curl\nAPI_KEY=offline-fixture\nENDPOINT=http://127.0.0.1:{server.server_port}/v1/chat/completions\nMODEL=test-model\nCONTEXT_K=1024\nCONTEXT_BUDGET=200000\nAUTO_TITLE=off\n')
    (cfg/'界面.txt').write_text('指标栏显示 = 未命中输入,上下文,模型,入,出,缓存,速度,首字,阈值\n')
    env = dict(os.environ,HOME=folder,TMPDIR=folder,MXY_CONFIG=str(cfg/'config.txt'),no_proxy='127.0.0.1',NO_PROXY='127.0.0.1')
    # 12 行窄屏：不能有「…」截断
    with Terminal([binary],env,12,41) as tty:
        tty.expect('输入 /help')
        os.write(tty.master,b'zero\r')
        tty.expect('上下文')
        import re as _re
        text = _re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', tty.output.decode('utf-8','replace'))
        keys = ('上下文','读取','输出','缓存命中','未命中','速度','首字','阈值','窗口')
        bad = ' …' in text
        assert not bad, '指标栏仍有省略号截断'
        for k in ('未命中','上下文','输出','缓存命中','速度','首字','阈值','窗口'):
            assert k in text, f'12 行时丢了 {k}'
        tty.expect('就绪'); time.sleep(0.3)   # 等这一轮收尾，否则 /quit 会被当成插话
        os.write(tty.master,b'/quit\r'); tty.expect('\x1b[?1049l'); tty.finish(0)

    with Terminal([binary],env,40,41) as tty:
        tty.expect('输入 /help')
        for mode in ['zero','hit','missing']:
            os.write(tty.master,mode.encode()+b'\r')
            panel(tty,mode)
        # Observe a fresh draw after resizing and toggling data view.
        for height in [20,12,40]:
            tty.resize(height,41);tty.process.send_signal(signal.SIGWINCH)
            tty.expect('上下文')
            if height >= 20:
                tty.expect('缓存命中');tty.expect(' tok/s')
        os.write(tty.master,b'\t');tty.expect('数据视图');os.write(tty.master,b'\t');panel(tty,'missing')
        values = re.findall(rb'([0-9]+\.[0-9]+) tok/s',tty.output)
        assert values and 65 < float(values[-1]) < 155, values[-1:]
        tty.expect('就绪'); time.sleep(0.3)
        os.write(tty.master,b'/quit\r');tty.expect('\x1b[?1049l');tty.finish(0)
    server.shutdown()
    print('Installed metrics passed: 41 columns, 40/20/12 rows, Tab, 9 fields, known/unknown/zero cache, budget, generation-only rate')
