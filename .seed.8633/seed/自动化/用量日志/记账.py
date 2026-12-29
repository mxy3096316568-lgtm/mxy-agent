# -*- coding: utf-8 -*-
"""
用量记账 —— 读内核的 usage.log，算积分，写当天一个 txt。

设计要点（改之前先看这里）：

1. 不记游标，每次全量重算
   usage.log 是追加式的，每行带 ts。脚本每次把「当天的所有行」重新求和，
   覆盖写结果文件。好处是幂等 —— 跑一百次和跑一次结果一样，不会重复计数，
   也不怕中途崩了留下半截状态。

2. 补课，不靠准点
   每天 00:00~01:00 本该结算前一天，但手机可能关机、断网、被 Doze 压后。
   所以定时任务每 15 分钟醒一次，检查「usage.log 里有哪天已经过去了、
   但还没封账」，有就补上。无论什么时候醒，缺的都会补齐。

3. 滚动兜住
   内核在 usage.log 超 10MB 时改名成 usage.log.1 再重写。脚本两个文件都读
   （先 .1 后 log，按整行去重），所以滚动当天不会丢记录。

4. 封账标记
   某天封账后写 .final-YYYYMMDD，之后不再重算，防止 usage.log 滚动后
   历史数字被改小。

用法：
  记账.py --today        只重算今天（钩子每次回复后调）
  记账.py --catchup      补所有该封账但没封的日期（定时任务调）
  记账.py --date 2026-12-10
  记账.py --rebuild      全部重算（含已封账，用来纠错）
"""

import json
import os
import re
import sys
import datetime
from collections import defaultdict

HOME = os.path.expanduser("~")
USAGE = os.path.join(HOME, ".mxy", "usage.log")
# 内核在 usage.log 超 10MB 时把它改名成 usage.log.1，然后从空文件重新写。
# 所以「当天」的记录可能横跨两个文件：滚出去的老记录在 .1，新的在 log。
# 读的时候 .1 在前、log 在后，拼起来才是完整流水。
USAGE_OLD = USAGE + ".1"

# 账单 txt 输出目录（用户指定，看起来方便）
OUTDIR = "/storage/emulated/0/MXY/Token"
# 脚本自己的东西（设置、封账标记、日志）留在原地，不占用户视野
WORKDIR = "/sdcard/MXY/自动化/用量日志"
SETTINGS = os.path.join(WORKDIR, "设置.txt")

# ---- 默认设置（设置.txt 里可以覆盖） ----
DEFAULTS = {
    "峰谷计价": "off",          # on = 按 DeepSeek 官方峰谷价（见下方 PEAK_HOURS）
    # 套餐额度。总量单位是积分（100 积分 = 1 元）。
    # 起始日期之前、结束日期之后的日子不算进本套餐。
    # 新价起始日期：这天（含）起用 DeepSeek 官方峰谷价；之前的天继续用旧价
    "新价起始日期": "2099-01-01",
    "套餐总量": "45000",
    "起始日期": "2026-12-09",
    "结束日期": "2027-01-10",
}

# DeepSeek 官方 deepseek-flash（DeepSeek-V4.1-Flash-1214）定价，元/百万 token
# 官方 https://api-docs.deepseek.com/zh-cn/quick_start/pricing （2026-12-17 查）
#   高峰：输入未命中 2 / 缓存命中 0.04 / 输出 8
#   空闲：输入未命中 1 / 缓存命中 0.02 / 输出 4（正好是高峰的一半）
# 高峰时段：北京时间周一至周五（不含法定节假日）9:00-12:00、14:00-18:00
# 其余时段（含周末、法定节假日全天）为空闲时段。单位是元，脚本里乘 POINTS_PER_YUAN。
PRICE_UNCACHED = 2.0     # 高峰输入（未命中）
PRICE_CACHED = 0.04      # 高峰缓存命中输入
PRICE_OUTPUT = 8.0       # 高峰输出
POINTS_PER_YUAN = 100    # 100 积分 = 1 元

# 旧价（阿里云百炼口径，2026-12-17 及之前适用）：2 / 0.2 / 3.0，当时峰谷计价关着，全天平价
OLD_UNCACHED = 2.0
OLD_CACHED = 0.2
OLD_OUTPUT = 3.0


def load_settings():
    s = dict(DEFAULTS)
    if os.path.exists(SETTINGS):
        try:
            for line in open(SETTINGS, encoding="utf-8"):
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                k, v = k.strip(), v.strip()
                if k in s:
                    s[k] = v
        except Exception:
            pass
    return s


# 高峰时段（北京时间，小时区间 [起, 止)）。官方：9:00-12:00、14:00-18:00。
PEAK_HOURS = ((9, 12), (14, 18))
HOLIDAY_FILE = os.path.join(WORKDIR, "节假日.json")
_假日缓存 = {}


def _load_holidays():
    """返回 (全天放假日 set, 补班日 set)。文件读不到就当没有节假日。"""
    global _假日缓存
    try:
        st = os.stat(HOLIDAY_FILE)
        key = (st.st_mtime, st.st_size)
    except Exception:
        return set(), set()
    if _假日缓存.get("key") == key:
        return _假日缓存["off"], _假日缓存["work"]
    off, work = set(), set()
    try:
        d = json.load(open(HOLIDAY_FILE, encoding="utf-8"))
        for y in d.values():
            off.update(y.get("off") or [])
            work.update(y.get("work") or [])
    except Exception:
        pass
    _假日缓存 = {"key": key, "off": off, "work": work}
    return off, work


def price_of(ts, s, date_str=None):
    """这一条记录适用的 (未命中价, 缓存价, 输出价, 是否空闲)，元/百万 token。
    新价起始日期之前 = 旧价（全天平价）；之后 = DeepSeek 官方峰谷价。"""
    if date_str is None:
        date_str = datetime.datetime.fromtimestamp(ts).strftime("%Y-%m-%d")
    start = (s.get("新价起始日期") or "").strip()
    if start and date_str < start:
        return OLD_UNCACHED, OLD_CACHED, OLD_OUTPUT, False
    off = is_offpeak(ts, s)
    m = 0.5 if off else 1.0
    return PRICE_UNCACHED * m, PRICE_CACHED * m, PRICE_OUTPUT * m, off


def is_offpeak(ts, s):
    """是否空闲时段（单价减半）。按响应结束时刻 ts 判定。
    规则（DeepSeek 官方 2026-12 公告）：北京时间周一至周五（不含法定节假日）9-12、14-18 为高峰，
    其余时间 + 周末 + 法定节假日全天为空闲。周六周日全天闲时 —— 调休补班日也算闲时。"""
    if s["峰谷计价"].lower() not in ("on", "1", "true", "yes"):
        return False
    dt = datetime.datetime.fromtimestamp(ts)
    dstr = dt.strftime("%Y-%m-%d")
    off, work = _load_holidays()
    if dstr in off:
        return True
    # 只按星期几判工作日：周六周日一律闲时（含调休补班日，官方 2026-12 公告改的）
    workday = dt.weekday() < 5
    if not workday:
        return True
    h = dt.hour
    return not any(a <= h < b for a, b in PEAK_HOURS)


def _iter_lines():
    """按时间顺序吐原始行：先 .1（滚出去的老记录），再 usage.log（新的）。

    去重按整行文本，只为了防止滚动瞬间同一行被两边都读到。
    两条一模一样的请求 ts 一定不同，所以整行去重不会误杀真记录。
    """
    seen = set()
    for path in (USAGE_OLD, USAGE):
        if not os.path.exists(path):
            continue
        try:
            f = open(path, encoding="utf-8", errors="replace")
        except Exception:
            continue
        with f:
            for line in f:
                line = line.strip()
                if not line or line in seen:
                    continue
                seen.add(line)
                yield line


def read_usage():
    """返回 {日期str: [记录, ...]}"""
    days = defaultdict(list)
    if not os.path.exists(USAGE) and not os.path.exists(USAGE_OLD):
        return days
    for line in _iter_lines():
        try:
            r = json.loads(line)
            ts = int(r["ts"])
            rec = {
                "ts": ts,
                "date": datetime.datetime.fromtimestamp(ts).strftime("%Y-%m-%d"),
                "prompt": int(r.get("prompt_tokens") or 0),
                "completion": int(r.get("completion_tokens") or 0),
                "cached": int(r.get("cached_tokens") or 0),
            }
        except Exception:
            continue          # 坏行跳过，不影响整本账
        if rec["cached"] > rec["prompt"]:
            rec["cached"] = rec["prompt"]      # 防御：缓存不可能大于总输入
        days[rec["date"]].append(rec)
    return days


def settle(records, s):
    """把一天的记录汇总成结果 dict"""
    total_prompt = total_completion = total_cached = 0
    points = 0.0
    offpeak_cnt = 0
    for r in records:
        un = r["prompt"] - r["cached"]
        u_p, c_p, o_p, off = price_of(r["ts"], s, r["date"])
        if off:
            offpeak_cnt += 1
        cost = (un / 1e6 * u_p
                + r["cached"] / 1e6 * c_p
                + r["completion"] / 1e6 * o_p)
        points += cost * POINTS_PER_YUAN
        total_prompt += r["prompt"]
        total_completion += r["completion"]
        total_cached += r["cached"]
    return {
        "日期": None,
        "请求次数": len(records),
        "闲时次数": offpeak_cnt,
        "总消耗Token": total_prompt + total_completion,
        "未命中输入": total_prompt - total_cached,
        "缓存命中输入": total_cached,
        "输出Token": total_completion,
        "积分": points,
    }


def write_day(date_str, agg, s, final):
    agg["日期"] = date_str

    total_in = agg["缓存命中输入"] + agg["未命中输入"]
    hit_pct = (agg["缓存命中输入"] / total_in * 100) if total_in else 0.0

    lines = [
        f"日期: {date_str}",
        f"总消耗Token: {agg['总消耗Token']}",
        f"未命中输入: {agg['未命中输入']}",
        f"缓存命中输入: {agg['缓存命中输入']}",
        f"输出Token: {agg['输出Token']}",
        f"今日累计消耗积分: {agg['积分']:.2f}",
        "",
        f"请求次数: {agg['请求次数']}（其中闲时 {agg['闲时次数']} 次）",
        f"折合金额: {agg['积分'] / POINTS_PER_YUAN:.4f} 元",
        f"缓存命中率: {hit_pct:.1f}%（缓存 {agg['缓存命中输入']} / 总输入 {total_in}）",
        f"状态: {'已封账' if final else '进行中'}",
        f"更新时间: {datetime.datetime.now():%Y-%m-%d %H:%M:%S}",
    ]

    os.makedirs(OUTDIR, exist_ok=True)
    path = os.path.join(OUTDIR, f"{date_str}.txt")
    # tmp 文件名带 pid：定时任务和手动跑撞在同一秒时，
    # 共用一个 .tmp 会互相删掉对方刚写的文件 → FileNotFoundError。
    tmp = f"{path}.{os.getpid()}.tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(tmp, path)          # 原子替换，不会读到半截文件
    return path, agg


def marker(date_str):
    # 封账标记放工作目录，不放进 Token/，用户那里只留干净的账单 txt
    return os.path.join(WORKDIR, f".final-{date_str.replace('-', '')}")


def is_final(date_str):
    return os.path.exists(marker(date_str))


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    os.makedirs(WORKDIR, exist_ok=True)
    s = load_settings()
    days = read_usage()
    args = sys.argv[1:]
    today = datetime.date.today().strftime("%Y-%m-%d")

    if not args:
        print(__doc__)
        return

    mode = args[0]

    if mode == "--date" and len(args) > 1:
        d = args[1]
        if d not in days:
            print(f"{d} 没有记录")
            return
        path, agg = write_day(d, settle(days[d], s), s, is_final(d))
        print(f"写入 {path}  积分 {agg['积分']:.2f}")

    elif mode == "--today":
        if today not in days:
            # 今天还没产生用量，不建空文件
            return
        path, agg = write_day(today, settle(days[today], s), s, False)
        print(f"{today} 积分 {agg['积分']:.2f}（{agg['请求次数']} 次请求）")

    elif mode == "--catchup":
        # 所有「已经过去、但没封账」的日期，包括今天之前漏掉的
        done = []
        for d in sorted(days):
            if d >= today:
                continue            # 今天及以后不算封账
            if is_final(d):
                continue
            path, agg = write_day(d, settle(days[d], s), s, True)
            open(marker(d), "w").close()
            done.append(f"{d} → {agg['积分']:.2f} 积分")
        # 顺便刷一下今天的实时数字
        if today in days:
            write_day(today, settle(days[today], s), s, False)
        if done:
            print("补封账：")
            for x in done:
                print("  " + x)
        else:
            print("没有待封账的日期")

    elif mode == "--rebuild":
        for d in sorted(days):
            fin = d < today
            path, agg = write_day(d, settle(days[d], s), s, fin)
            if fin:
                open(marker(d), "w").close()
            print(f"{d} → {agg['积分']:.2f} 积分，{agg['请求次数']} 次请求")
        print("全部重算完成")

    else:
        print(__doc__)


if __name__ == "__main__":
    main()