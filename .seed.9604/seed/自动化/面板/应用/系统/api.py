# -*- coding: utf-8 -*-
"""
系统 + 用量 合并页（底栏「系统」那一格）。

    /api/系统/状态     电量 / 磁盘 / 内存 / 负载
    /api/系统/用量     今天 + 本月 + 套餐额度 + 近 7 天（口径同 自动化/用量日志/记账.py）
"""

import datetime
import os
import threading
import time

ROUTES = {}

# 电量缓存：termux-battery-status 单次 0.3 秒起（系统忙时更久），
# 是整页唯一慢的项。所以缓存 20 秒，过期了丢后台线程刷新，
# 页面永远拿缓存，不会转圈等。第一次没缓存时才同步读一次。
_锁 = threading.Lock()
_电量 = {"ts": 0.0, "数据": None}
_取数中 = [False]


def _读(p):
    try:
        with open(p, encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except Exception:
        return ""


def _GB(n):
    return "%.1f G" % (n / 1024 ** 3)


def 电量():
    """走 termux-battery-status（真实，带温度和电流）；读不到才退回 sysfs。

    这个命令单次 0.3 秒起，慢。所以：
      有缓存且不超过 20 秒 → 直接给缓存
      缓存过期 → 立刻返回旧值，同时丢后台线程去取新的（不阻塞页面）
      第一次（没缓存）→ 才同步读一次
    """
    with _锁:
        旧 = _电量["数据"]
        新鲜 = 旧 is not None and time.time() - _电量["ts"] < 20
        要取 = not 新鲜 and not _取数中[0]
        if 要取:
            _取数中[0] = True

    if 旧 is None:
        # 冷启动：只能同步读一次。
        # 读不到就返回 None（页面保留原样），**绝不把「未知」写进缓存** ——
        # 写了之后 20 秒内每次请求都拿这坨「未知」当数据回，页面就一直未知。
        v = _电量直读()
        with _锁:
            if _有效(v):
                _电量["数据"] = v
                _电量["ts"] = time.time()
            else:
                _电量["ts"] = time.time() - 15      # 5 秒后能再试
                v = None
            _取数中[0] = False
        return v

    if 要取:
        threading.Thread(target=_后台取电量, daemon=True).start()
    return 旧


def _后台取电量():
    try:
        v = _电量直读()
        with _锁:
            if _有效(v):
                _电量["ts"] = time.time()
                _电量["数据"] = v
            else:
                # 这次没读到（termux-api 偶尔不给数据）→ 保留上次的真值，
                # 时间戳往回拨，5 秒后就能再试
                _电量["ts"] = time.time() - 15
    except Exception:
        pass
    finally:
        with _锁:
            _取数中[0] = False


def _有效(v):
    """"未知" 不算数据：termux-api 偶尔会空手回来，别拿它覆盖真的读数。"""
    return isinstance(v, dict) and v.get("剩余") not in (None, "", "未知")


def _状态中文(s):
    """电池状态英文 → 中文。没有映射就用原文，总比「未知」强。"""
    m = {"CHARGING": "充电中", "DISCHARGING": "放电中", "NOT_CHARGING": "未充电",
         "FULL": "已充满", "UNKNOWN": "未知", None: "未知", "": "未知"}
    return m.get(s, s if s else "未知")


def _插头中文(s):
    m = {"AC": "充电器", "USB": "USB", "WIRELESS": "无线", "DOCK": "底座"}
    return m.get(s, s if s else "未知")


def _电量直读():
    """优先走 termux-battery-status（真实、带温度电流），读不到再退回 sysfs。

    sysfs 那套在 Android 11+ 上大部分被 SELinux 挡住，只剩 reading 不可靠，
    所以别依赖它当主路径。termux-api 偶尔空手回来（stdout 不是 JSON），
    所以读不到就重试一次再看 sysfs。
    """
    import json
    import shutil
    import subprocess

    if shutil.which("termux-battery-status"):
        for _ in range(2):
            try:
                # 超时别给太长：机器忙时（AI 在思考）一次挂 8 秒，
                # 两次重试 + 每秒一次的状态推送就把请求线程全堵死了。
                out = subprocess.run(["termux-battery-status"],
                                     capture_output=True, text=True, timeout=2.5)
                b = json.loads(out.stdout or "{}")
                if b.get("percentage") is None:
                    continue
                pct = b.get("percentage")
                r = {"剩余": "%s %%" % pct,
                     "状态": _状态中文(b.get("status"))}
                if b.get("temperature"):
                    r["温度"] = "%.1f °C" % b["temperature"]
                if b.get("plugged") and b["plugged"] != "UNPLUGGED":
                    r["充电方式"] = _插头中文(b["plugged"])
                if b.get("current") is not None:
                    r["电流"] = "%.0f mA" % (b["current"] / 1000.0)
                if b.get("voltage"):
                    r["电压"] = "%.2f V" % (b["voltage"] / 1000.0)
                if b.get("cycle"):
                    r["循环次数"] = "%s 次" % b["cycle"]
                return r
            except Exception:
                continue

    cap = _读("/sys/class/power_supply/battery/capacity")
    st = _读("/sys/class/power_supply/battery/status")
    温度 = _读("/sys/class/power_supply/battery/temp")
    out = {"剩余": (cap + " %") if cap.isdigit() else "未知",
           "状态": _状态中文(st)}
    if 温度.lstrip("-").isdigit():
        out["温度"] = "%.1f °C" % (int(温度) / 10.0)
    return out


def 磁盘():
    try:
        v = os.statvfs("/sdcard")
        总 = v.f_blocks * v.f_frsize
        剩 = v.f_bavail * v.f_frsize
        已用 = 总 - v.f_bfree * v.f_frsize
        return {"总": _GB(总), "已用": _GB(已用), "剩余": _GB(剩),
                "使用率": "%.0f%%" % (已用 / 总 * 100 if 总 else 0)}
    except Exception as e:
        return {"错误": str(e)}


def 内存():
    info = {}
    for line in _读("/proc/meminfo").splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            info[k.strip()] = int(v.split()[0]) * 1024 if v.split() else 0
    总 = info.get("MemTotal", 0)
    可用 = info.get("MemAvailable", 0)
    if not 总:
        return {"错误": "读不到"}
    return {"总": _GB(总), "可用": _GB(可用),
            "占用": "%.0f%%" % ((总 - 可用) / 总 * 100)}


_uptime锁 = threading.Lock()
_uptime缓存 = {"ts": 0.0, "文本": ""}


def _uptime输出():
    """Android 上 /proc/uptime 和 /proc/loadavg 都是 Permission denied，
    只能走 uptime 命令。输出形如：
        14:10:23 up 21:00,  load average: 22.81, 23.54, 23.65

    uptime 每调一次都要起个子进程（约 5ms），实时推送每几秒问一次受不了，
    所以缓存 10 秒，两个函数共用。"""
    import shutil
    import subprocess

    with _uptime锁:
        if time.time() - _uptime缓存["ts"] < 30:
            return _uptime缓存["文本"]
    if not shutil.which("uptime"):
        return ""
    try:
        txt = subprocess.run(["uptime"], capture_output=True, text=True,
                             timeout=3).stdout
    except Exception:
        txt = ""
    with _uptime锁:
        _uptime缓存["ts"] = time.time()
        _uptime缓存["文本"] = txt
    return txt


def 运行时长():
    import re

    m = re.search(r"up\s+(?:(\d+)\s+days?,?\s*)?(\d+):(\d+)", _uptime输出())
    if not m:
        return "未知"
    d, h, mi = int(m.group(1) or 0), int(m.group(2)), int(m.group(3))
    return ("%d 天 " % d if d else "") + "%d 小时 %d 分" % (h, mi)


def 负载():
    import re

    m = re.search(r"load averages?:\s*([\d.]+),\s*([\d.]+),\s*([\d.]+)",
                  _uptime输出())
    return " / ".join(m.groups()) if m else "未知"


_开机 = [0.0]


def _开机时刻():
    """开机时间戳（uptime -s）。读不到返回 0，页面就显示未知。"""
    if _开机[0]:
        return _开机[0]
    import subprocess

    try:
        s = subprocess.run(["uptime", "-s"], capture_output=True, text=True,
                           timeout=3).stdout.strip()
        _开机[0] = datetime.datetime.strptime(s, "%Y-%m-%d %H:%M:%S").timestamp()
    except Exception:
        _开机[0] = 0.0
    return _开机[0]


def 状态(q):
    """设备页只留四样：电量、内存可用、储存可用、运行时间。

    另外给「运行秒」和「时间戳」—— 页面拿它们自己在本地每秒走，
    不用等服务端推（秒数每次都在变，推了就是每秒一帧，白烧电）。"""
    b = 电量() or {}
    盘 = 磁盘() or {}
    存 = 内存() or {}
    现 = time.time()
    开 = _开机时刻()
    电 = {k: b[k] for k in ("剩余", "状态", "温度") if k in b}
    return {
        # 读不到电量就干脆不给这个字段 —— 给个空 dict 页面会把「—」清成一格空白，
        # 不给的话页面保留上一次的真值，看着只是「没更新」。
        **({"电量": 电} if 电 else {}),
        "储存": {"可用": 盘.get("剩余"), "总": 盘.get("总")},
        "内存": {"可用": 存.get("可用"), "总": 存.get("总")},
        "运行秒": int(现 - 开) if 开 else 0,
        "时间": datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S"),
        "时间戳": int(现),
    }


# ---------------- 用量（原 应用/用量） ----------------

import importlib.util

账本路径 = "/sdcard/MXY/自动化/用量日志/记账.py"
_缓存 = {"ts": 0.0, "数据": None, "档": None}

# usage.log 的位置（和 记账.py 里的常量一致），用来判断「账本有没有动过」。
# 没动过就直接给缓存 —— 全量重算一次 0.2 秒，不能每秒白算。
日志们 = ("/data/data/com.termux/files/home/.mxy/usage.log",
          "/data/data/com.termux/files/home/.mxy/usage.log.1")


def _档():
    """账本指纹：修改时间 + 大小。变了才需要重算。"""
    out = []
    for p in 日志们:
        try:
            st = os.stat(p)
            out.append((st.st_mtime, st.st_size))
        except Exception:
            out.append(None)
    return tuple(out)


def _账本():
    spec = importlib.util.spec_from_file_location("mxy_记账", 账本路径)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def _元(积分, z):
    return round(积分 / z.POINTS_PER_YUAN, 3)


def _套餐(z, s, days, 今天):
    """套餐额度：按 起始日期 ~ 结束日期 累计。
    返回 None 表示没配套餐，前端就不显示这张卡。"""
    try:
        总量 = float(s.get("套餐总量") or 0)
    except Exception:
        总量 = 0.0
    if 总量 <= 0:
        return None

    def 日(str_):
        try:
            return datetime.datetime.strptime(str_.strip(), "%Y-%m-%d").date()
        except Exception:
            return None

    起 = 日(s.get("起始日期") or "") or 今天
    止 = 日(s.get("结束日期") or "") or 今天

    已用 = 0.0
    for d, recs in days.items():
        if not recs:
            continue
        try:
            dd = datetime.datetime.strptime(d, "%Y-%m-%d").date()
        except Exception:
            continue
        if 起 <= dd <= 今天:
            已用 += z.settle(recs, s)["积分"]

    剩 = max(0.0, 总量 - 已用)
    已过 = max(0, (今天 - 起).days) + 1          # 含今天
    总天 = max(1, (止 - 起).days + 1)
    # 剩余天数按「到结束日 00:00 还剩几个完整 24 小时」算，跟官网口径一致。
    # 不能直接用 (止 - 今天).days —— 那样不管现在几点都多算一天。
    _剩秒 = (datetime.datetime.combine(止, datetime.time(0, 0))
             - datetime.datetime.now()).total_seconds()
    还剩天 = max(0, int(_剩秒 // 86400))

    return {
        "总量": round(总量, 2),
        "已用": round(已用, 2),
        "剩余": round(剩, 2),
        "已用占比": round(已用 / 总量 * 100, 2),
        "剩余占比": round(剩 / 总量 * 100, 2),
        "日均": round(已用 / 已过, 1) if 已过 else 0,
        "进度天": 已过,
        "总天": 总天,
        "剩余天": 还剩天,
        "起始": 起.strftime("%Y-%m-%d"),
        "结束": 止.strftime("%Y-%m-%d"),
    }


def _重算(档):
    now = time.time()
    z = _账本()
    s = z.load_settings()
    days = z.read_usage()
    今天 = datetime.date.today()

    def 天(dstr):
        return z.settle(days.get(dstr, []), s)

    def 包(a):
        return {
            "请求": a["请求次数"],
            "积分": round(a["积分"], 2),
            "元": _元(a["积分"], z),
            "token": a["总消耗Token"],
            "闲时": a["闲时次数"],
        }

    t = 包(天(今天.strftime("%Y-%m-%d")))
    y = 包(天((今天 - datetime.timedelta(days=1)).strftime("%Y-%m-%d")))

    t["额度"] = 0
    t["占比"] = 0
    套 = _套餐(z, s, days, 今天)

    近7天 = []
    for i in range(6, -1, -1):
        d = (今天 - datetime.timedelta(days=i)).strftime("%Y-%m-%d")
        近7天.append({"日期": d, "短": d[5:], **包(天(d))})

    前缀 = 今天.strftime("%Y-%m")
    月请求 = 月积分 = 月token = 0
    for d, recs in days.items():
        if d.startswith(前缀) and recs:
            a = z.settle(recs, s)
            月请求 += a["请求次数"]
            月积分 += a["积分"]
            月token += a["总消耗Token"]

    数据 = {
        "今天": t,
        "昨天": y,
        "套餐": 套,
        "近7天": 近7天,
        "本月": {"月": 前缀, "请求": 月请求, "积分": round(月积分, 2),
                 "元": _元(月积分, z), "token": 月token},
        "生成时间": datetime.datetime.now().strftime("%H:%M:%S"),
    }
    with _汇总锁:
        _缓存["ts"] = now
        _缓存["档"] = 档
        _缓存["数据"] = 数据
    return 数据


# 单飞：同一时刻只允许一个线程重算账本（一次 0.3~0.5 秒，8 线程一起来就是 4 秒）。
# 页面挂着 2 条 SSE + 一次 api 调用，加上 AI 在思考时 usage.log 每秒都在变，
# 不加锁就是「每个请求各算一遍」，直接把请求线程占满、页面空着。
_汇总锁 = threading.Lock()
_在算 = [False]


def _后台重算(档):
    try:
        _重算(档)
    except Exception:
        pass
    finally:
        with _汇总锁:
            _在算[0] = False


def 汇总():
    """账本没动过、且不超过 30 秒 → 直接给缓存。
    否则：有旧值就立刻返回旧值 + 丢后台重算（跟电量一个套路），
    只有第一次（没缓存）才同步算一次。"""
    now = time.time()
    档 = _档()
    旧 = _缓存["数据"]
    if (旧 is not None and _缓存["档"] == 档
            and now - _缓存["ts"] < 30):
        return 旧
    with _汇总锁:
        要算 = not _在算[0]
        if 要算:
            _在算[0] = True
    if 旧 is None:
        try:
            return _重算(档)
        finally:
            with _汇总锁:
                _在算[0] = False
    if 要算:
        threading.Thread(target=_后台重算, args=(档,), daemon=True).start()
    return 旧


def 摘要():
    try:
        d = 汇总()
        t = d["今天"]
        return "余 %.1f%% · %d 积分" % (d["套餐"]["剩余占比"], d["套餐"]["剩余"]) if d.get("套餐") else "今天 %.2f 元" % t["元"]
    except Exception:
        return ""


ROUTES["状态"] = 状态
ROUTES["用量"] = lambda q: 汇总()
ROUTES[""] = 状态
