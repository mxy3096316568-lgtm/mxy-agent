#!/usr/bin/env python3
"""GitHub 好玩的：每天挑一批最近新建、star 涨得快的小项目，写一句人话介绍，推通知 + 落盘。

用法：
    python3 gh好玩.py          # 跑一次（发通知 + 写 02-文档/GitHub好玩的/<日期>.md/.json）
    python3 gh好玩.py --list   # 只列出抓到什么，不调模型、不发通知、不落盘
定时：由 定时.sh 每 15 分钟拉起（job 6008），脚本自己判点（>=06:00）+ 判重。

三组查询：
    小而美 · 终端小工具   —— topic:tui / topic:terminal / topic:cli
    实用 · 手机上能装     —— topic:termux / topic:android
    实用 · 自己搭         —— topic:self-hosted
只收中文项目：描述里汉字 >=4 直接收；否则查 README 前 6000 字，汉字 >=60 才算「适配过中文」，
纯英文的丢掉并记进 ~/.mxy/gh-fun/en.json（以后不再查第二次）。
描述里带 ai/llm/gpt/claude/mcp 之类 AI 套壳词的过滤掉（排除词）。
成本：每次 6 个 GitHub 搜索 + 最多 40 个 README + 1 次模型调用。
失败降级：模型挂了就用仓库自己的 description。
"""


import json
import re
import subprocess
import sys
import time
import urllib.parse
import urllib.request
from datetime import datetime, timedelta
from pathlib import Path

WS = Path("/sdcard/MXY")
CFG = WS / "配置/config.txt"
STATE = Path.home() / ".mxy/gh-fun"
LOG = STATE / "log.txt"
SEEN = STATE / "seen.json"
OUT_DIR = WS / "02-文档/GitHub好玩的"
NOTIFY_ID = "mxy-gh-fun"
CHANNEL = "gh-fun"

新鲜天数 = 30      # 时序窗口：created/pushed 都按这个天数算
每组最多 = 8       # 每组最多留几条

# (分组名, 搜索 q 模板, 最少 star) —— {起} 会换成日期
# pushed:> 表示最近还在更新的老项目也算，created:> 只要新仓库
查询 = [
    ("小而美 · 终端小工具", "topic:tui created:>{起} stars:>30", 30),
    ("小而美 · 终端小工具", "topic:terminal created:>{起} stars:>50", 50),
    ("小而美 · 终端小工具", "topic:cli created:>{起} stars:>100", 100),
    ("实用 · 手机上能装", "安卓 in:name,description created:>{起} stars:>3", 3),
    ("实用 · 手机上能装", "topic:termux created:>{起} stars:>3", 3),
    ("实用 · 手机上能装", "topic:android created:>{起} stars:>50", 50),
    ("实用 · 自己搭", "topic:self-hosted created:>{起} stars:>100", 100),
]

# 描述里带这些的一律丢掉：AI 套壳 / 中转站 / 引流那类，太吵
排除词 = re.compile(
    r"(?i)\b(ai|llm|gpt|claude|gemini|chatbot|agent|mcp|uncensored|openai|prompt)\b|"
    r"大模型|中转|套壳|不限内容|比价|人工智能|知识库|知识图谱|AI渗透|AI编程|AI助手|AI工具"
)

PROMPT = """下面是今天从 GitHub 挑出来的{数}个项目（都是最近一个月冒头、或者还在活跃更新的）。

请给每个项目写一句中文介绍，说清「这是个啥、能干嘛」，最多 30 个字，人话，不要营销腔。
不要编造，材料里没写的功能别加。

输出格式：每行一条，就写 `编号|一句话`，不要序号标题、不要空行、不要别的废话。
例：
3|把手机当服务器用的轻量文件管理器

材料：
{料}"""


def log(msg):
    STATE.mkdir(parents=True, exist_ok=True)
    with LOG.open("a", encoding="utf-8") as f:
        f.write(f"[{datetime.now():%F %T}] {msg}\n")


def cfg(key):
    m = re.search(rf"^\s*{key}\s*=\s*(.+)$", CFG.read_text(encoding="utf-8"), re.M)
    return m.group(1).strip() if m else ""


# ---------- 中文判定 ----------

汉字 = re.compile(r"[\u4e00-\u9fff]")
EN_FILE = STATE / "en.json"
看README次数 = 40          # 每次最多查这么多个 README（core 配额 5000/h，主要是省时间）
看README秒数 = 120         # 查 README 最多花这么久，超了剩下的当英文处理


def 描述够中文(desc):
    return len(汉字.findall(desc or "")) >= 4


def 查readme中文(名, 预算):
    """README 前 6000 字里汉字 ≥60 个 = 适配过中文。查不到一律当英文。"""
    if 预算["次"] <= 0 or time.time() > 预算["截止"]:
        return False
    预算["次"] -= 1
    try:
        r = subprocess.run(
            ["gh", "api", f"repos/{名}/readme", "-H", "Accept: application/vnd.github.raw"],
            capture_output=True, text=True, timeout=25)
        if r.returncode == 0:
            return len(汉字.findall(r.stdout[:6000])) >= 60
    except Exception as e:
        log(f"查 README 失败 {名}: {e}")
    return False


# ---------- 抓 ----------

def 搜(q, 最少star=0):
    """走 gh api（已登录，30 次/小时）；gh 不在就退回匿名 API。"""
    url = ("search/repositories?q=" + urllib.parse.quote(q)
           + "&sort=stars&order=desc&per_page=20")
    raw = None
    try:
        r = subprocess.run(["gh", "api", url], capture_output=True, text=True, timeout=40)
        if r.returncode == 0 and r.stdout.strip():
            raw = json.loads(r.stdout)
    except Exception as e:
        log(f"gh api 异常: {e}")
    if raw is None:
        req = urllib.request.Request(
            "https://api.github.com/" + url,
            headers={"User-Agent": "mxy-gh-fun/1.0",
                     "Accept": "application/vnd.github+json"})
        raw = json.loads(urllib.request.urlopen(req, timeout=25).read())
    return raw.get("items", [])


def 抓全部(去重库):
    起 = (datetime.now() - timedelta(days=新鲜天数)).strftime("%Y-%m-%d")
    组, 报错 = {}, []
    本轮见 = set()
    预算 = {"次": 看README次数, "截止": time.time() + 看README秒数}
    try:
        英文缓存 = set(json.loads(EN_FILE.read_text(encoding="utf-8")))
    except Exception:
        英文缓存 = set()
    新英文 = set()
    for 组名, 模版, _ in 查询:
        try:
            items = 搜(模版.format(起=起))
        except Exception as e:
            报错.append(f"{模版}: {e}")
            log(f"搜索失败 {模版}: {e}")
            continue
        for it in items:
            名 = (it.get("full_name") or "").strip()
            if not 名 or it.get("fork") or it.get("archived"):
                continue
            if 名 in 去重库 or 名 in 本轮见:
                continue
            if 排除词.search((it.get("description") or "")):
                continue
            # 只要中文的：描述里汉字≥4 直接放行；否则看 README，仍没中文就丢
            原述 = re.sub(r"\s+", " ", it.get("description") or "").strip()
            if not 描述够中文(原述):
                if 名 in 英文缓存:
                    continue
                if not 查readme中文(名, 预算):
                    新英文.add(名)
                    continue
            本轮见.add(名)
            组.setdefault(组名, []).append({
                "组": 组名,
                "名字": 名,
                "链接": it.get("html_url") or ("https://github.com/" + 名),
                "星": int(it.get("stargazers_count") or 0),
                "语言": it.get("language") or "",
                "原述": re.sub(r"\s+", " ", it.get("description") or "").strip(),
                "一句话": "",
                "建库": (it.get("created_at") or "")[:10],
                "时间": datetime.now().strftime("%Y-%m-%d %H:%M"),
            })
    # 每组截断到上限（搜索已按 star 降序，保持顺序）
    for k in 组:
        组[k] = 组[k][:每组最多]
    if 新英文:
        try:
            EN_FILE.write_text(json.dumps(sorted(英文缓存 | 新英文), ensure_ascii=False),
                               encoding="utf-8")
        except Exception as e:
            log(f"写 en.json 失败: {e}")
    return 组, 报错


# ---------- 模型 ----------

def 调模型(条):
    料 = "\n".join(
        f"[{i}] {it['名字']} ★{it['星']} {it['语言'] or '?'} —— {it['原述'] or '（无描述）'}"
        for i, it in enumerate(条, 1)
    )
    body = json.dumps({
        "model": cfg("MODEL"),
        "messages": [{"role": "user", "content": PROMPT.format(数=len(条), 料=料)}],
        "max_tokens": 2000,
        "temperature": 0.3,
    }).encode()
    req = urllib.request.Request(
        cfg("ENDPOINT").rstrip("/") + "/chat/completions", data=body,
        headers={"Content-Type": "application/json",
                 "Authorization": "Bearer " + cfg("API_KEY")})
    正文 = ""
    for 第 in range(2):
        r = json.loads(urllib.request.urlopen(req, timeout=120).read())
        正文 = r["choices"][0]["message"].get("content", "").strip()
        if 正文:
            break
        log(f"模型返回空 content（第 {第 + 1} 次）")
    if not 正文:
        raise RuntimeError("模型返回为空")

    映射 = {}
    for 行 in 正文.splitlines():
        行 = 行.strip()
        m = re.match(r"^\[?(\d+)\]?\s*[|｜]\s*(.+)$", 行)
        if m:
            话 = m.group(2).strip().strip("*").strip()
            if 话:
                映射[int(m.group(1))] = 话
    if not 映射:
        raise RuntimeError("模型返回没按格式来")
    for i, it in enumerate(条, 1):
        it["一句话"] = 映射.get(i, "")
    return len(映射)


def 降级稿(条):
    for it in 条:
        it["一句话"] = it["原述"][:60] or "（没描述，点开看）"


# ---------- 通知 & 落盘 ----------

def 发通知(标题, 内容):
    r = subprocess.run([
        "termux-notification", "--id", NOTIFY_ID, "--channel", CHANNEL,
        "--title", 标题, "--content", 内容,
        "--priority", "default", "--sound",
        "--icon", "star",
        "--button1", "看全部",
        "--button1-action",
        "bash -l -c 'termux-open-url http://127.0.0.1:8080/#/%E5%A5%BD%E7%8E%A9'",
    ], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip() or "termux-notification 失败")


def 落盘(日期, 标题, 各组):
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    行 = [f"# {标题}", ""]
    for 组名, 条 in 各组.items():
        if not 条:
            continue
        行.append(f"【{组名}】")
        for it in 条:
            行.append(f"· {it['一句话'] or it['原述']}（{it['名字']} ★{it['星']}，"
                       f"{it['语言'] or '?'}）[{it['名字']}]({it['链接']})")
        行.append("")
    p = OUT_DIR / f"{日期}.md"
    p.write_text("\n".join(行), encoding="utf-8")

    平 = [it for 条 in 各组.values() for it in 条]
    p.with_suffix(".json").write_text(
        json.dumps(平, ensure_ascii=False, indent=1), encoding="utf-8")
    return p


# ---------- 主流程 ----------

def 跑一次(dry=False):
    now = datetime.now()
    STATE.mkdir(parents=True, exist_ok=True)
    try:
        去重库 = set(json.loads(SEEN.read_text(encoding="utf-8")))
    except Exception:
        去重库 = set()

    各组, 报错 = 抓全部(去重库)
    平 = [it for 条 in 各组.values() for it in 条]
    if not 平:
        log("今天没抓到新项目，跳过" + ("；" + "；".join(报错) if 报错 else ""))
        return False

    if dry:
        print(f"抓到 {len(平)} 个（去重后）")
        for 组名, 条 in 各组.items():
            print(f"【{组名}】{len(条)} 条")
            for it in 条:
                print(f"  ★{it['星']:<6} {it['名字']:<42} {it['语言'] or '-':<12} {it['原述'][:60]}")
        return True

    成功 = True
    try:
        命中 = 调模型(平)
        if 命中 < max(1, len(平) // 3):
            raise RuntimeError(f"模型只回了 {命中}/{len(平)} 条")
        # 模型漏掉的条目用仓库原描述补上，别留空
        for it in 平:
            if not it["一句话"]:
                it["一句话"] = (it["原述"][:60] or "（没描述，点开看）")
    except Exception as e:
        log(f"模型失败，走原描述: {e}")
        降级稿(平)
        成功 = False

    标题 = f"GitHub 好玩的 · {now:%m月%d日}"
    简介 = "\n".join(f"· {it['一句话'] or it['原述']}（★{it['星']}）" for it in 平[:8])
    try:
        发通知(标题, 简介[:1200])
    except Exception as e:
        log(f"通知失败: {e}")
    文件 = 落盘(f"{now:%Y-%m-%d}", 标题, 各组)

    if 成功:
        SEEN.write_text(json.dumps(list(去重库) + [it["名字"] for it in 平], ensure_ascii=False),
                        encoding="utf-8")
    (STATE / f".sent-{now:%Y%m%d}").write_text(str(now), encoding="utf-8")
    log(f"完成：{len(平)} 条，模型 {'成功' if 成功 else '降级'}，落盘 {文件.name}")
    return True


if __name__ == "__main__":
    if "--list" in sys.argv[1:]:
        跑一次(dry=True)
    else:
        跑一次()
