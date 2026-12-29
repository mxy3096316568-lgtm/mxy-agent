# -*- coding: utf-8 -*-
"""列出正在跑的 python 脚本。

数据来源：/proc/<pid>/cmdline（ps 的中文路径会变成 ???，不能用）。
  · 只认 python 解释器起的进程
  · 跳过 .mxy_py_*.py 这种临时脚本（工具调用时的中转文件）
  · 名 = 命令里第一个 .py 的文件名；有认识的就换成人话名
  · 秒 = 已运行秒数，页面拿它本地每秒走，不靠推送
"""

import os
import re
import subprocess
import time

_这里 = os.path.dirname(os.path.abspath(__file__))
_根 = os.path.abspath(os.path.join(_这里, "..", "..", "..", ".."))

# 启动器（~/.local/bin/xxx.sh）→ 人话名
任务名 = {
    "weather-check.sh": "天气播报",
    "usage-check.sh": "用量记账",
    "backup-check.sh": "每日备份",
    "notify-server-up.sh": "通知服务保活",
    "github-backup-check.sh": "GitHub 备份",
    "oss-backup-check.sh": "OSS 自动备份",
    "ai-daily-check.sh": "AI 早报",
}

# 上次跑的时刻看哪个文件的 mtime（没有就不显示，不瞎猜）
上次文件 = {
    "oss-backup-check.sh": "~/.mxy/oss-last",
    "github-backup-check.sh": "~/.mxy/ws-backup.log",
    "ai-daily-check.sh": "自动化/AI早报/定时.log",
    "usage-check.sh": "自动化/用量日志/定时任务.log",
    "backup-check.sh": "自动化/部署/备份.log",
    "notify-server-up.sh": "~/.mxy/notify-server.log",
}

认识 = {
    "panel.py": "面板（手机助手后台）",
    "notify_server.py": "通知服务",
    "ai早报.py": "AI 早报生成",
    "备正文.py": "早报正文预抓",
    "网页.py": "B站下载网页",
}

# 网页类服务：跑着就在面板上显示网址，给按钮能开关（命令在 清单.tsv 里登记）
服务表 = [
    {"名": "B站下载网页", "端口": 8099, "特征": "bili下载/网页.py",
     "切换": "切换 B站下载网页", "局域网": True},
]


def _局域网IP():
    """手机在 wifi 里的地址。认 wlan0（UDP 探路会探到 docker/vpn 的假地址上）。"""
    import re
    try:
        t = subprocess.run(["ifconfig", "wlan0"], capture_output=True,
                           text=True, timeout=5).stdout
        m = re.search(r"inet\s+(\d+\.\d+\.\d+\.\d+)", t)
        if m:
            return m.group(1)
    except Exception:
        pass
    import socket
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(0.3)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return ""


_IP缓 = [0.0, ""]


def 局域网IP():
    if not _IP缓[1] or time.time() - _IP缓[0] > 300:
        _IP缓[1] = _局域网IP()
        _IP缓[0] = time.time()
    return _IP缓[1]


def 取服务(脚本表=None):
    """服务卡片：{名, 网址, 局域网网址, 跑, pid, 秒}。跑没跑靠 /proc 的命令行里有没有那个脚本。"""
    表 = 脚本表 if 脚本表 is not None else 取脚本()
    ip = 局域网IP()
    out = []
    for s in 服务表:
        x = next((y for y in 表 if s["特征"] in y["命令"]), None)
        网址 = "http://127.0.0.1:%d/" % s["端口"]
        out.append({"名": s["名"], "网址": 网址,
                    "局域网": ("http://%s:%d/" % (ip, s["端口"])) if ip else "",
                    "能外机": bool(s.get("局域网")),
                    "切换": s["切换"],
                    "跑": bool(x), "pid": x["pid"] if x else 0,
                    "秒": x["秒"] if x else 0})
    return out

_上次 = {"ts": 0.0, "数据": None, "缓存双": 0.0}
_开机 = [None]   # 开机时刻（unix 秒），只问一次 uptime -s 就缓存住


def _开机秒():
    """开机到现在的秒数。Termux 里 /proc/uptime 读不到，只能问 uptime -s。"""
    import subprocess
    import datetime
    if _开机[0] is None:
        try:
            s = subprocess.run(["uptime", "-s"], capture_output=True, text=True,
                               timeout=5).stdout.strip()
            _开机[0] = datetime.datetime.strptime(s, "%Y-%m-%d %H:%M:%S").timestamp()
        except Exception:
            _开机[0] = 0.0
    if not _开机[0]:
        return 0.0
    return max(0.0, time.time() - _开机[0])


def _参数(pid):
    try:
        with open("/proc/%s/cmdline" % pid, "rb") as f:
            b = f.read()
    except Exception:
        return []
    return [x for x in b.decode("utf-8", "replace").split("\0") if x]


def 取脚本():
    """返回 [{pid, 名, 秒, 命令}]，跑得久的排前面。"""
    up = _开机秒()
    out = []
    try:
        pids = [p for p in os.listdir("/proc") if p.isdigit()]
    except Exception:
        return out
    for pid in pids:
        参 = _参数(pid)
        if not 参:
            continue
        整 = " ".join(参)
        if "python" not in os.path.basename(参[0]):
            continue
        if ".mxy_py_" in 整:
            continue
        名 = ""
        for tok in 参:
            if tok.endswith(".py"):
                名 = os.path.basename(tok)
        名 = 认识.get(名, 名) or "python"
        try:
            # /proc/pid/stat 第 22 个字段 = 进程启动后的时钟滴答数（HZ=100）
            起 = float(open("/proc/%s/stat" % pid).read().split(") ")[1].split()[19]) / 100.0
            秒 = max(0, int(up - 起)) if up else 0
        except Exception:
            秒 = 0
        out.append({"pid": int(pid), "名": 名, "秒": 秒, "命令": 整})
    out.sort(key=lambda x: -x["秒"])
    return out


def 脚本(q):
    单 = int((q or {}).get("单", "0") or 0)
    表 = 取脚本()
    return {"脚本": 表, "数量": len(表), "时间戳": int(time.time()), "单": 单,
            "服务": 取服务(表)}


_挂缓 = [0.0, {}]


def _挂表():
    """termux-job-scheduler --pending → {jobid: {"period": 毫秒, "脚本": 启动器名}}
    每次要 fork 一个进程，所以缓存 20 秒。"""
    if time.time() - _挂缓[0] < 20 and _挂缓[1]:
        return _挂缓[1]
    out = {}
    try:
        s = subprocess.run(["termux-job-scheduler", "--pending"],
                           capture_output=True, text=True, timeout=8).stdout
    except Exception:
        return out
    for ln in s.splitlines():
        m = re.match(r"Pending Job (\d+): (\S+)\s+\(periodic: (\d+)ms\)", ln)
        if not m:
            continue
        out[m.group(1)] = {"period": int(m.group(3)),
                           "脚本": os.path.basename(m.group(2))}
    _挂缓[0], _挂缓[1] = time.time(), out
    return out


def _登记表():
    """boot-tasks.sh 里登记该挂的 job → {jobid: (启动器名, 周期毫秒)}"""
    p = os.path.join(_根, "自动化", "开机", "boot-tasks.sh")
    out = {}
    try:
        t = open(p, encoding="utf-8").read()
    except Exception:
        return out
    m = re.search(r"for spec in ([^\n]+)", t)
    if not m:
        return out
    for jid, name, per in re.findall(r'"(\d+)\s+([\w.-]+)\s+(\d+)"', m.group(1)):
        out[jid] = (name, int(per))
    return out


def _上次(启动器):
    f = 上次文件.get(启动器)
    if not f:
        return None
    p = os.path.expanduser(f) if f.startswith("~") else os.path.join(_根, f)
    try:
        return int(os.path.getmtime(p))
    except Exception:
        return None


def 定时任务():
    """登记表 ∪ 实际挂着的。登记了没挂 → 挂了 False；挂着没登记 → 未登记 True。"""
    挂 = _挂表()
    登 = _登记表()
    out = []
    见过 = set()
    for jid, (name, per) in sorted(登.items()):
        见过.add(jid)
        j = 挂.get(jid)
        out.append({"job": int(jid), "名": 任务名.get(name, name), "启动器": name,
                    "周期": j["period"] if j else per, "挂了": bool(j),
                    "未登记": False, "上次": _上次(name)})
    for jid, v in sorted(挂.items()):
        if jid in 见过:
            continue
        out.append({"job": int(jid), "名": 任务名.get(v["脚本"], v["脚本"]),
                    "启动器": v["脚本"], "周期": v["period"], "挂了": True,
                    "未登记": True, "上次": _上次(v["脚本"])})
    return out


def _清单():
    """同目录 清单.tsv：一行一条  名字<TAB>命令<TAB>说明"""
    p = os.path.join(_这里, "清单.tsv")
    out = []
    try:
        for ln in open(p, encoding="utf-8"):
            ln = ln.strip()
            if not ln or ln.startswith("#"):
                continue
            格 = ln.split("\t")
            if len(格) < 2:
                continue
            out.append({"名": 格[0], "命令": 格[1],
                        "说明": 格[2] if len(格) > 2 else ""})
    except Exception:
        pass
    return out


_跑日志 = os.path.expanduser("~/.mxy/面板跑脚本.log")


def 跑(q, 文件=None):
    """POST /api/脚本/跑 —— 只认清单里登记过的「名字」，不收命令字符串。"""
    名 = str((q or {}).get("名", ""))
    行 = None
    for x in _清单():
        if x["名"] == 名:
            行 = x
            break
    if 行 is None:
        return {"错误": "清单里没有这个：" + 名,
                "可用": [x["名"] for x in _清单()]}
    try:
        os.makedirs(os.path.dirname(_跑日志), exist_ok=True)
        f = open(_跑日志, "a")
        f.write("\n[%s] 面板点了「%s」→ %s\n"
                % (time.strftime("%F %T"), 名, 行["命令"]))
        f.flush()
        pr = subprocess.Popen(["bash", "-c", 行["命令"]], cwd=_根,
                              stdin=subprocess.DEVNULL, stdout=f, stderr=f,
                              start_new_session=True)
        return {"ok": True, "名": 名, "pid": pr.pid}
    except Exception as e:
        return {"错误": str(e)}


def 全(q):
    表 = 取脚本()
    return {"脚本": 表, "定时": 定时任务(), "常用": _清单(),
            "服务": 取服务(表), "时间戳": int(time.time())}


ROUTES = {"": 脚本, "脚本": 脚本, "全": 全}
POSTS = {"跑": 跑}

