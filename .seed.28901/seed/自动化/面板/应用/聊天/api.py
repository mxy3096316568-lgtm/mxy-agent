# -*- coding: utf-8 -*-
"""面板 · 聊天

三件事，别的不做：
  1. 网页发一句话 → 写进内核的 inbox（FIFO）→ 终端里那条会话收到
  2. 终端里的对话 → 读 .会话/*.json → SSE 推回网页（只读，不改内核）
  3. 网页传图 → 存到 03-临时/上传/ → 先发 /img 路径，隔一秒再发文字

用法（由 panel.py 自动加载，不用手动跑）：
    浏览器打开 http://127.0.0.1:8080/#/聊天

两个踩过的坑：
  * inbox 是「单槽」——内核一次 read(8192) 只取最后一行，前面的全丢。
    所以 /img 和文字必须分两次写，中间隔开（这里 sleep 1 秒）。
  * FIFO 没读端时 open() 会一直阻塞。用 O_NONBLOCK 打开，没读端直接报错。
"""

import glob
import json
import os
import time

INBOX = os.environ.get("MXY_INBOX") or os.path.expanduser("~/.mxy/inbox")
SESS_DIR = "/sdcard/MXY/.会话"
UPLOAD = "/sdcard/MXY/03-临时/上传"
状态文件 = os.path.expanduser("~/.mxy/状态.json")
最大条数 = 30           # 推回网页的消息条数上限
每条第字 = 6000         # 单条最多推这么多字，防止一次塞爆 SSE

_缓存 = [None, None, []]


# ---------------- inbox ----------------
def _写inbox(一行, 等秒=0):
    """往内核 inbox 写一行 = 终端里输入一句话。写不进去抛异常。"""
    if not os.path.exists(INBOX):
        raise RuntimeError("找不到 %s，内核没初始化过？" % INBOX)
    # 先等一会：内核忙的时候 FIFO 里的东西要排队，连着写会互相覆盖
    if 等秒:
        time.sleep(等秒)
    fd = os.open(INBOX, os.O_WRONLY | os.O_NONBLOCK)
    try:
        os.write(fd, (一行.rstrip("\n") + "\n").encode("utf-8"))
    finally:
        os.close(fd)


# ---------------- 会话落盘 ----------------
def _最新会话():
    try:
        files = glob.glob(os.path.join(SESS_DIR, "*.json"))
    except Exception:
        return None
    if not files:
        return None
    return max(files, key=os.path.getmtime)


def _纯文本(m):
    c = m.get("content")
    if not isinstance(c, str):
        return ""
    c = c.strip()
    if not c or c == "None":
        return ""
    return c


_标 = '{\n\t\t\t"role":\t'.encode()
_尾缓存 = []          # [路径, mtime, 大小, 消息, 总数]


def _排一条(m):
    role = m.get("role")
    if role not in ("user", "assistant"):
        return None
    t = _纯文本(m)
    if not t:
        return None
    n = len(t)
    if n > 每条第字:
        t = t[:每条第字] + "…（截断，共 %d 字）" % n
    try:
        时钟 = time.strftime("%H:%M", time.localtime(float(m.get("时间戳") or 0)))
    except Exception:
        时钟 = ""
    return {"角色": "你" if role == "user" else "MXY", "文字": t, "时间": 时钟}


def _尾消息(要=最大条数):
    """返回 (最近 要 条有效消息, 文件里消息总条数)。

    整解 10MB 的会话 json 要 0.1 秒，而 SSE 每秒都来问一遍 —— 每秒
    0.1 秒的卡顿（GIL），别的接口就一起慢。这里只 read 一遍（0.01s），
    靠 role 标记从尾部往前 raw_decode，够 要 条就停（0.005s）。
    """
    global _尾缓存
    f = _最新会话()
    if not f:
        return [], 0
    try:
        mt, sz = os.path.getmtime(f), os.path.getsize(f)
    except Exception:
        return [], 0
    if _尾缓存 and _尾缓存[:3] == [f, mt, sz]:
        return _尾缓存[3], _尾缓存[4]
    try:
        with open(f, "rb") as fp:
            b = fp.read()
    except Exception:
        return [], 0
    总数 = b.count(_标)            # 一条消息一个标记，数一下就行
    出 = []
    止 = 找 = len(b)
    while 找 > 0 and len(出) < 要:
        j = b.rfind(_标, 0, 找)
        if j < 0:
            break
        try:
            m, _ = json.JSONDecoder().raw_decode(
                b[j:止].decode("utf-8", "replace"))
            if isinstance(m, dict):
                r = _排一条(m)
                if r:
                    出.append(r)
        except Exception:
            pass
        止 = 找 = j
    出.reverse()
    _尾缓存 = [f, mt, sz, 出, 总数]
    return 出, 总数


def 忙不忙():
    """读 ~/.mxy/状态.json（内核钩子写的），判断我现在在不在干活。

    {"状态":"思考"|"工具"|"压缩"|"空闲"|"出错","工具":"读文件","时间":1797...}
    超过 10 分钟没更新的「忙」当假的 —— 终端可能被杀了，钩子没来得及写空闲。
    """
    空 = {"忙": False, "干的": "", "秒": 0}
    try:
        with open(状态文件, encoding="utf-8", errors="replace") as f:
            d = json.load(f)
    except Exception:
        return 空
    状 = d.get("状态") or ""
    try:
        秒 = max(0, int(time.time()) - int(d.get("时间") or 0))
    except Exception:
        秒 = 99999
    if 状 not in ("思考", "工具", "压缩") or 秒 > 600:
        return 空
    if 状 == "工具":
        干的 = "跑 " + (d.get("工具") or "工具")
    elif 状 == "压缩":
        干的 = "压缩上下文"
    else:
        干的 = "思考中"
    return {"忙": True, "干的": 干的, "秒": 秒}


def 状态(q):
    msgs, 总数 = _尾消息(最大条数)
    f = _最新会话()
    return {
        "总数": 总数,
        "消息": msgs,
        "会话": os.path.basename(f) if f else "",
        "终端在线": _终端在线(),
        "忙": {k: v for k, v in 忙不忙().items() if k != "秒"},
    }


def _终端在线():
    """FIFO 有读端就能非阻塞打开写端 —— 打不开说明终端里没跑内核。"""
    if not os.path.exists(INBOX):
        return False
    try:
        fd = os.open(INBOX, os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return False
    else:
        os.close(fd)
        return True


def 发(q, 文件=None):
    """发一句话；带图片时先发 /img，再发文字。"""
    if isinstance(q, str):
        q = {}
    文字 = (q.get("文字") or "").strip()
    存下 = []
    错误 = None

    for 字段, 名字, payload in (文件 or []):
        if not payload:
            continue
        try:
            os.makedirs(UPLOAD, exist_ok=True)
            名字 = os.path.basename(名字 or "图片.png")
            安全 = "".join(c for c in 名字 if c not in '/\\:*?"<>|') or "图片.png"
            路径 = os.path.join(UPLOAD, time.strftime("%m%d-%H%M%S-") + 安全)
            with open(路径, "wb") as fp:
                fp.write(payload)
            存下.append(路径)
        except Exception as e:
            错误 = "存图失败：%s" % e

    if not 文字 and not 存下:
        return {"错误": "空的，说点什么或者选张图"}

    try:
        if 存下:
            for p in 存下:
                _写inbox("/img " + p)
                time.sleep(1.0)      # 单槽：必须给内核时间把上一条读走
        if 文字:
            _写inbox(文字)
            time.sleep(0.3)
    except OSError as e:
        return {"错误": "终端这边没接住（%s）。确认终端里 MXY 正在等待输入。" % e}
    except Exception as e:
        return {"错误": str(e)}

    return {"ok": True, "发了": 文字, "图片": 存下, "错误": 错误}


# 提交接口（POST /api/聊天/发）
def 心跳(q):
    """只给转圈用：几百字节，每秒一次不心疼。
    对话内容走 状态 —— 那边内容不变就不推，不会每秒重发整段对话。"""
    # 不带「秒」：秒由浏览器自己数。带上就会每秒都算变化、每秒推一条。
    return {"忙": {k: v for k, v in 忙不忙().items() if k != "秒"},
            "终端在线": _终端在线()}


# 提交接口（POST /api/聊天/发）
POSTS = {"发": 发}
ROUTES = {"状态": 状态, "心跳": 心跳}
