<!-- 描述：内核钩子、配置项、上下文压缩机制、接口速查；改内核参数或写钩子前读 -->

# MXY 内核接口（8.4.27，接口版本 2）

需要给 MXY 加自动化、加通知、加外部触发时，**先读完这份再动手**。
下面每一条都不需要改内核本体。

## 1. 事件钩子（最常用）

位置：`<HOOKS_DIR>/<事件>.sh`，默认 `~/.termux/hooks/`；
**存在且可执行才会被调用**。超时由内核计时（`HOOK_TIMEOUT`，默认 3000ms），
到点强杀整个进程组。

| 事件 | 什么时候触发 |
|---|---|
| `turn_start.sh` | 用户发问、开始处理这一轮 |
| `turn_end.sh` | 这一轮正常结束（AI 已经给出最终回复） |
| `turn_error.sh` | 这一轮出错 / 被中断 |
| `tool_before.sh` | 每次工具执行前 |
| `tool_after.sh` | 每次工具执行后 |
| `compress.sh` | 自动压缩/归档发生之后 |

传参用环境变量（不污染 argv）：

| 变量 | 内容 |
|---|---|
| `MXY_EVENT` | 事件名，如 `turn_end` |
| `MXY_SESSION` | 会话 id |
| `MXY_TITLE` | 会话标题 |
| `MXY_TURN` | 已用轮数 |
| `MXY_INPUT` | 本轮用户输入（截到 2000 字，会标注截断） |
| `MXY_INPUT_FILE` | 输入全文路径（`~/.mxy/last-input.txt`） |
| `MXY_REPLY` | 本轮 AI 正文（截到 2000 字，会标注截断） |
| `MXY_REPLY_FILE` | 正文完整版落盘路径（`~/.mxy/last-reply.txt`） |
| `MXY_ERROR` | 出错原因**原文**（curl/服务端原始信息） |
| `MXY_ERROR_KIND` | 错误分类：`network` / `timeout` / `auth` / `ratelimit` / `server` / `moderation` / `tls` / `endpoint` / `aborted` / `unknown` |
| `MXY_CURL_CODE` | curl 退出码，没有则为空 |
| `MXY_USAGE_FILE` | 用量日志路径（`~/.mxy/usage.log`），钩子只读 |
| `MXY_HTTP_CODE` | HTTP 状态码，没有则为空 |
| `MXY_TOOL_NAME` / `MXY_TOOL_ARGS` | 工具钩子专用 |

回传（8.4.26 新增）：
- 钩子 **exit 99** = 用一句话让内核再跑一轮。
- 续跑文本优先级：`~/.mxy/retry.txt` 第一行 > `MXY_RETRY_TEXT` > 「继续」。
- 限流：每条用户消息最多自动续 **1 次**，用户发新消息后配额重置。

约束：
- 只在**交互模式**触发；`mxy -p` 要收钩子需显式 `MXY_HOOKS=1`。
- 钩子失败/超时/不存在都**静默**，不影响主流程；`MXY_DEBUG=1` 时
  原因写进 `~/.mxy/hook.log`。
- 钩子自己**必须及时返回**：超时会被内核强杀（含它派生的整组进程）。
  想跑长任务就 `setsid ... &` 然后立刻退出；实测后台子进程能活。
- 判断网络问题请用 `MXY_ERROR_KIND`，**不要解析中文**——
  `curl 退出码 28` 这句话里根本没有「超时」两个字。
- `/sdcard` 是 noexec，钩子必须放在 Termux 私有目录；要调工作区脚本就写个启动器。

例子（回合结束发通知）：
```bash
mkdir -p ~/.termux/hooks
cat > ~/.termux/hooks/turn_end.sh <<'SH'
#!/data/data/com.termux/files/usr/bin/bash
termux-notification --title "任务完成" --content "${MXY_REPLY:0:80}" --vibrate 200
SH
chmod +x ~/.termux/hooks/turn_end.sh
```

## 2. 状态文件与用量日志

`~/.mxy/state`，每轮更新，一行一个 `KEY=值`：

```
BUSY=1            # 1=正在处理，0=空闲
SESSION=...
TITLE=...
TURN=3
MODEL=deepseek-v4.1-flash-1017
PID=9412
UPDATED=1765338842
```

用途：定时任务先看 `BUSY`，忙就别来撞车。

`~/.mxy/usage.log` 是追加式用量出口：**每次 API 请求返回后写一行 JSON**，
跟钩子无关，`mxy -p` 也会写。超过 10MB 滚动成 `usage.log.1`。

```json
{"ts":1796892373,"model":"deepseek-chat","prompt_tokens":15000,
 "completion_tokens":800,"cached_tokens":12000,"turn":21,
 "session":"20261210-093717-..."}
```

- `cached_tokens` 取 `prompt_tokens_details.cached_tokens`，没有就是 0。
- 服务端没回 usage 的请求不会写，不编造数字。
- 记账脚本按行增量读，记录自己读到第几行即可。

## 3. 入站通道（让外部驱动 AI）

`~/.mxy/inbox` 是 FIFO。写一行 = 一句用户输入，接在**当前会话**里处理，上下文不丢。
8.4.26 起读端坏掉会自己重开，断网恢复后不用重启内核。

```bash
echo "看一下今天的通知日志" > ~/.mxy/inbox
```

注意：MXY 正在处理上一轮时不会立刻响应，会等这一轮结束再处理；不要一次性灌几百行。

## 4. 结构化输出（脚本调用）

```bash
mxy -p --json "说个数字"
```
```json
{"ok":true,"session":"...","title":"...","reply":"...","turn":1,
 "tools":[{"name":"执行命令","summary":"..."}],
 "usage":{"input":4718,"output":210,"cached":3800},"ms":3200}
```

## 4.5 看内核状态（只读，不用解锁）

内核本体受 `KERNEL_LOCK` 保护：**能看不能改**。这条对所有代码执行入口都生效 ——
`执行命令`（shell）、`跑Python`、插件（plugin.json 的 command）一套判定，没有哪条路能绕过去。

- 允许：`ls` / `cat` / `grep` / `stat` / `head` / `wc` / `strings` / `sha256sum` / `file`
- 拦截：`cp` / `mv` / `rm` / `sed -i` / 重定向写入 / `python3` 写文件 / 插件命令写文件

排查时最先跑这个：

```bash
mxy --内核
```

输出会告诉你：版本、接口版本、二进制路径/大小/修改时间/指纹、
KERNEL_LOCK 状态、配置路径、工作区、模型、端点、超时、钩子与 INBOX 状态，
以及**工作区里有没有与当前版本同号的源码**。

> 常见坑：装的内核版本和源码树版本对不上，改的不是实际在跑的那个。
> 先用 `mxy --内核` 和 `mxy --版本` 对齐再动手。

## 5. 能力探测

```bash
mxy --接口 --json
# {"interface_version":2,"version":"8.4.19","capabilities":[...]}
```

外部脚本先查这个，不要靠猜——猜错的代价是静默失效。

## 6. 其它已有接口（不用改内核）

| # | 接口 | 落点 | 谁能改 |
|---|---|---|---|
| 1 | 插件 | `plugins/<名>/plugin.json` | 加目录 + 重启 |
| 2 | 工具包（MCP） | `工具包/<名>/`（配置.json + 说明书.md） | 加目录 + 启用 |
| 3 | 技能 | `skills/*.md`（本文件就是一个） | 直接写文件 |
| 4 | 配置 | `配置/*.txt`、`配置/*.md` | 每轮重读 |
| 5 | 会话 | `.会话/<id>.json` | 只读/备份 |
| 6 | 交接 | `05-交接/AGENTS.md` | 写文件 |
| 7 | 自动化 | `自动化/<名>/` + `~/.termux/tasker/` | 只有存在，不自动跑 |

## 7. 环境变量

```
MXY_CONFIG         指定配置文件
MXY_DEBUG          打印调试日志
MXY_KERNEL_UNLOCK  临时解锁内核保护（只认 1 / on / true / yes / 开，别的值一律不解锁）
MXY_KIT_LOG        工具包日志
```

## 8. 坑

- `/sdcard` 是 **noexec**：工作区里的 `.sh`、`.py` 不能直接执行，要么 `bash 路径`，要么做个 `~/.local/bin/` 启动器。
- 钩子里别调用 `mxy -p`（不会触发钩子，但会占资源）。
- 钩子最多 3 秒，别在里面跑长任务；要跑就 `nohup ... &` 丢后台。
