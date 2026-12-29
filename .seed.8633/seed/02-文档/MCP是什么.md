# MCP 是什么，我们是怎么接的

## 一句话

MCP（Model Context Protocol）是「AI 和外部工具之间的一套说话规矩」。
对面那个程序按这套规矩回答，我们就能把它的本事当成工具给模型用。

## 它解决什么问题

以前加一个能力，要么改内核（写死一个工具），要么让模型自己敲命令
（不稳，得猜参数）。MCP 让**外部程序自己声明**：

    "我这里有 3 个工具：apk_解包 / apk_打包 / zip_压缩，
     参数长这样，返回值长这样。"

内核只负责把这段声明翻成模型能懂的工具表，然后转发调用。

## 我们这边的接线（已经通了）

    工具包/<名字>/配置.json    ← 地址
    工具包/<名字>/说明书.md    ← 给人看的一句话/什么时候用

配置.json（手机上 MT管理器 的真实例子）：

    {
      "类型": "mcp",
      "传输": "http",
      "地址": "http://127.0.0.1:8888/mcp",
      "超时": 30,
      "默认启用": false
    }

启动时内核做的事：

    1) initialize            握手（报上自己是谁）
    2) notifications/initialized
    3) tools/list            拿到对方的工具清单
    4) 把这些工具并进给模型的工具表
    5) 模型要调用时 → tools/call → 把结果原样带回对话

也就是说：**对方升级了工具，我们这边不用改任何代码**，重启一次就同步过来。

## 自动重连（7.2 起自己会连，不用你点）

| 情况 | 现在的行为 |
|---|---|
| 服务没开着（比如 MT管理器没启动） | 本轮没有它的工具；后台按 1.5s→3s→6s→12s→24s 退避自己再试 |
| 用着用着服务挂了 | 那一次调用返回「工具包掉线了：已自动标记」，并把工具表作废 |
| 服务恢复后 | **下一轮自己重新握手**，工具自动回到表里，不用手动 enable |
| 重启 mxy | 你启用过的包记在 `配置/工具包启用.txt`，重启照样自动连 |

所以你只管把 MT管理器 打开，其余交给内核。

想看重连过程：`MXY_KIT_LOG=/tmp/kit.log mxy`，日志里会写每次尝试与失败原因。

## 和插件有什么不同

| | 插件 | 工具包 / MCP |
|---|---|---|
| 跑在哪 | 本机 shell | 任意进程/机器，说 HTTP |
| 加一个能力 | 写一个 plugin.json | 对面实现协议即可，可多工具 |
| 语言 | 随便，能跑就行 | 随便，能说 JSON-RPC 就行 |
| 适合 | 一两个小动作 | 一整套外部服务（如 MT管理器） |

## 最小可用示例（想自己试的话）

随便找个能起 HTTP 的地方跑：

    python3 - <<'PY'
    from http.server import BaseHTTPRequestHandler, HTTPServer
    import json
    class H(BaseHTTPRequestHandler):
        def do_POST(self):
            r=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            m=r.get('method')
            if m=='initialize': res={"protocolVersion":"2024-11-05","capabilities":{},"serverInfo":{"name":"demo","version":"1"}}
            elif m=='tools/list': res={"tools":[{"name":"say","description":"回一句话","inputSchema":{"type":"object","properties":{"t":{"type":"string"}}}}]}
            elif m=='tools/call': res={"content":[{"type":"text","text":"你说：%s"%((r.get('params') or {}).get('arguments') or {}).get('t','')}]}
            else: res={}
            b=json.dumps({"jsonrpc":"2.0","id":r.get("id"),"result":res}).encode()
            self.send_response(200); self.send_header('Content-Length',str(len(b))); self.end_headers(); self.wfile.write(b)
    HTTPServer(('127.0.0.1',8788),H).serve_forever()
    PY

然后建 工具包/演示/配置.json：

    {"类型":"mcp","地址":"http://127.0.0.1:8788","默认启用":true}

重启 mxy，`mxy --接口` 里就能看到这个包已启用，模型也能直接调 `say`。
