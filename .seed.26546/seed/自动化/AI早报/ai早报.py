#!/usr/bin/env python3
"""AI 早/晚报：抓国内外权威源 → 模型挑重点写成人话 → 发通知 + 落盘。

用法：
    python3 ai早报.py                  # 按现在时间自动判时段，发一条
    python3 ai早报.py --slot morning   # 指定时段 morning / night
    python3 ai早报.py --list           # 只列抓到的条数，不调模型、不发通知
定时：由 定时.sh 每 15 分钟拉起，脚本自己判时段 + 判重。

成本：每次只调 1 次模型（约 3k 输入 / 1k 输出），一天 2 次。
失败降级：模型挂了就发纯标题列表，保证当天不断更。
"""

import html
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
STATE = Path.home() / ".mxy/ai-daily"
LOG = STATE / "log.txt"
SEEN = STATE / "seen.json"
OUT_DIR = WS / "02-文档/AI早报"
NOTIFY_ID = "mxy-ai-daily"
CHANNEL = "ai-daily"

SLOTS = {
    "morning": ("早", "07:30", 14),
    "night": ("晚", "20:30", 12),
}

# (来源名, 地址, 是否 AI 专用源)  —— AI 专用源不按关键词过滤
FEEDS = [
    # ---- 国外 AI 公司官方 ----
    ("OpenAI", "https://openai.com/news/rss.xml", True),
    ("Google DeepMind", "https://deepmind.google/blog/rss.xml", True),
    ("Google AI", "https://blog.google/technology/ai/rss/", True),
    ("微软 AI", "https://news.microsoft.com/source/topics/ai/feed/", True),
    ("微软研究院", "https://www.microsoft.com/en-us/research/feed/", True),
    # ---- 国内 AI 公司官方 ----
    ("通义千问", "https://qwenlm.github.io/blog/index.xml", True),
    # ---- 国内 AI 垂直 / 权威科技媒体 ----
    ("新智元", "https://www.aiera.com.cn/feed", True),
    ("量子位", "https://www.qbitai.com/feed", True),
    ("人民网科技", "http://www.people.com.cn/rss/scitech.xml", False),
    ("IT之家", "https://www.ithome.com/rss/", False),
    # ---- 国外权威媒体 AI 频道 ----
    ("The Verge AI", "https://www.theverge.com/rss/ai-artificial-intelligence/index.xml", True),
    ("MIT Tech Review AI", "https://www.technologyreview.com/topic/artificial-intelligence/feed/", True),
    ("Wired AI", "https://www.wired.com/feed/tag/ai/latest/rss", True),
    ("AWS ML", "https://aws.amazon.com/blogs/machine-learning/feed/", True),
    # ---- 综合科技站，按关键词过滤（2026-12-26 实测可用） ----
    ("虎嗅", "https://www.huxiu.com/rss/0.xml", False),
    ("CNBC Tech", "https://www.cnbc.com/id/19854910/device/rss/rss.html", False),
    ("Ars Tech Lab", "https://feeds.arstechnica.com/arstechnica/technology-lab", False),
]

# 没有 RSS 的官方源，直接抠官网网页。每个函数返回 (条, err)
# 外加一手源：arXiv API、HF 每日论文、HN 首页、GitHub 新库 / 新版本（都是接口，函数在下面）
网页源 = [
    ("Anthropic", lambda: 抓Anthropic()),
    ("DeepSeek", lambda: 抓DeepSeek()),
    ("arXiv cs.AI", lambda: 抓arxiv()),
    ("HF 每日论文", lambda: 抓hf论文()),
    ("Hacker News", lambda: 抓hn()),
    ("GitHub 新库", lambda: 抓gh新库()),
    ("GitHub 发布", lambda: 抓gh发布()),
]

# 官方源单独标出来，写稿时放【官方发布】那段
官方源 = {"OpenAI", "Google DeepMind", "Google AI", "微软 AI", "微软研究院",
          "通义千问", "Anthropic", "DeepSeek"}
# 国内源（写稿时标出国家 + 官方/第三方，模型照着归四段）
国内源 = {"新智元", "量子位", "IT之家", "人民网科技", "通义千问", "虎嗅", "DeepSeek"}

# 时效窗口：早/晚各 12h 一班，24 小时正好覆盖上一班（2026-12-27 定）
时效小时 = 24

KEYWORDS = re.compile(
    r"\bAI\b|A\.I\.|人工智能|大模型|大语言模型|机器学习|深度学习|算力|智能体|Agent|GPT|ChatGPT|"
    r"OpenAI|Anthropic|Claude|Gemini|DeepSeek|Kimi|豆包|通义|千问|Qwen|文心|智谱|GLM|MiniMax|"
    r"月之暗面|混元|星火|讯飞|Nvidia|英伟达|机器人|自动驾驶|Llama|Meta AI|Mistral|Perplexity|"
    r"Grok|xAI|Copilot|Codex|Sora|语音助手|多模态|生成式|文生图|文生视频|推理模型|对话模型",
    re.I,
)

# 整份汇总帖（「IT早报 1227」「本周 AI 盘点」这类）一律不要
汇总帖 = re.compile(r"早报|晚报|周报|日报|简报|汇总|一览|速览|盘点|综述|要闻")


def log(msg):
    STATE.mkdir(parents=True, exist_ok=True)
    with LOG.open("a", encoding="utf-8") as f:
        f.write(f"[{datetime.now():%F %T}] {msg}\n")


def cfg(key):
    m = re.search(rf"^\s*{key}\s*=\s*(.+)$", CFG.read_text(encoding="utf-8"), re.M)
    return m.group(1).strip() if m else ""


# ---------- 抓取 ----------

def 转时间(时间串):
    """RFC822（RSS）和 ISO8601（Atom / API）都认，转成本地 naive 时间；认不出返回 None。"""
    s = (时间串 or "").strip()
    if not s:
        return None
    t = None
    try:
        from email.utils import parsedate_to_datetime
        t = parsedate_to_datetime(s.replace("+000", "+0000"))
    except Exception:
        try:
            t = datetime.fromisoformat(s.replace("Z", "+00:00"))
        except Exception:
            return None
    if t.tzinfo:
        t = t.astimezone().replace(tzinfo=None)
    return t


def 太旧(时间串, 小时=时效小时):
    """超过窗口就当旧闻，不拿旧稿顶今天的早报。解析不出来当新的留着。"""
    t = 转时间(时间串)
    if not t:
        return False
    return (datetime.now() - t) > timedelta(hours=小时)


def 抓源(name, url, only_ai, 窗口=None, 要关键词=True):
    """窗口=None 用默认 24h；要关键词=False 时不过关键词（Release 标题是版本号，过不了）。"""
    try:
        req = urllib.request.Request(url, headers={
            "User-Agent": "Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36",
            "Accept": "application/rss+xml,application/xml,text/xml,*/*",
        })
        raw = urllib.request.urlopen(req, timeout=20).read().decode("utf-8", "replace")
    except Exception as e:
        return [], f"{name} 抓取失败: {e}"

    条 = []
    # 容错解析：直接切 <item> / <entry>，不管 XML 是否合法
    for blk in re.findall(r"<(?:item|entry)\b.*?</(?:item|entry)>", raw, re.S)[:40]:
        def pick(tag):
            if tag == "link":
                # Atom 的 <link rel="alternate" href="..."/> 自闭合，正则拿不到内容
                mn = re.search(r'<link[^>]*href="([^"]+)"', blk)
                if mn:
                    return mn.group(1).strip()
            m = re.search(rf"<{tag}[^>]*>(.*?)</{tag}>", blk, re.S)
            if not m:
                return ""
            t = m.group(1)
            t = re.sub(r"<!\[CDATA\[(.*?)\]\]>", r"\1", t, flags=re.S)
            t = re.sub(r"<[^>]+>", "", t).strip()
            if tag == "link" and not t.startswith("http"):
                mn = re.search(r'href="([^"]+)"', blk)
                if mn:
                    t = mn.group(1)
            return t

        标题, 链接, 时间 = pick("title"), pick("link"), pick("pubDate") or pick("updated")
        if not 标题:
            continue
        标题 = re.sub(r"\s+", " ", 标题)[:120]
        if 时间 and 太旧(时间, 窗口 or 时效小时):
            continue
        摘要 = pick("description") or pick("summary") or pick("content:encoded")
        摘要 = re.sub(r"\s+", " ", 摘要)[:160]
        # 官方源也要过关键词：OpenAI 的「人权/隐私/城市」这类稿不算 AI 新闻
        # 综合站只认标题命中，别再靠摘要里的「自动驾驶」把坦克 300 拉进来
        命中 = (not 要关键词) or bool(KEYWORDS.search(标题)) or (only_ai and bool(KEYWORDS.search(摘要)))
        if not 命中:
            continue
        条.append({"源": name, "标题": 标题, "链接": 链接, "时间": 时间, "摘要": 摘要})
    return 条, None



def 抓全部(去重库):
    所有, 报错 = [], []

    def 收(got, err):
        if err:
            报错.append(err)
        for it in got:
            if 汇总帖.search(it["标题"]):
                continue
            key = it["链接"] or (it["源"] + it["标题"])
            if key in 去重库:
                continue
            it["key"] = key
            it.setdefault("摘要", "")
            所有.append(it)

    for name, url, only_ai in FEEDS:
        收(*抓源(name, url, only_ai))
    for name, fn in 网页源:
        收(*fn())
    return 所有, 报错


# ---------- 写稿 ----------

PROMPT = """你是 AI 领域的科技编辑，给一位普通读者写《AI 早/晚报》。下面是刚从 AI 公司官方渠道和权威媒体抓到的原始标题。

要求：
1. 只根据下面提供的标题和摘要写，不许编造、不许补充材料里没有的细节和数字。
2. 分四段，顺序固定，段标题必须一字不差、单独占一行：
【国内 · 官方发布】
【国内 · 第三方权威】
【国外 · 官方发布】
【国外 · 第三方权威】
每条材料后面括号里已经标了「国内/国外 · 官方/第三方」，照着它归类，不要自己改。官方发布比第三方权威优先。
3. 每条格式固定：以「· 」开头 → 说清这件事（先「发生了什么」，再「对谁有影响 / 意味着什么」，一到两句，最多三句，人话，别堆术语）→ 句尾用（来源）收尾 → 紧跟一个 [编号]，指向你用的是下面哪条原始材料。例：
· 某某公司发布某模型，上下文翻倍，普通用户本周就能用上。（量子位）[3]
4. 按重要性排序，重大的多给一点说明，小新闻一句话。
5. 总共挑 {n} 条左右；某一段没有可用内容就写一行「今天暂无」。
6. 不要写开场白、不要写总结段、不要用 markdown 符号（不要 **、不要 ###）。
7. 中文表述，英文媒体来源要翻成中文说清楚。
8. 和 AI 毫无关系的条目（游戏、手机降价、房地产、餐饮等纯消费新闻）直接丢掉，不要写进去。
9. 只讲 AI 公司/大模型/算力/产品发布/研究进展这类正事；不是 AI 公司官方发布、也不是权威媒体报道 AI 的内容，一律不要。

原始材料（格式：[编号] 来源 | 标题 —— 摘要）：
{src}
"""


def 日期太旧(日期串, 天=1):
    """只给到日期的源（DeepSeek）：留今天和昨天。"""
    try:
        return (datetime.now().date() - datetime.strptime(日期串, "%Y-%m-%d").date()).days > 天
    except Exception:
        return False


def _取html(url):
    req = urllib.request.Request(url, headers={
        "User-Agent": "Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36",
        "Accept": "text/html,*/*",
    })
    return urllib.request.urlopen(req, timeout=20).read().decode("utf-8", "replace")


def 抓Anthropic():
    """官网新闻页（无 RSS）。每条有一张卡片，标题在 tileLink 里。"""
    try:
        raw = _取html("https://www.anthropic.com/news")
    except Exception as e:
        return [], f"Anthropic 抓取失败: {e}"
    条, 见过 = [], set()
    for blk in re.split(r"<article", raw)[1:]:
        m = re.search(r'<a class="W1FydW_tileLink" href="([^"]+)"[^>]*>'
                      r'<h[23][^>]*>(.*?)</h[23]>', blk, re.S)
        if not m:
            continue
        链 = m.group(1)
        题 = html.unescape(re.sub(r"<[^>]+>", "", m.group(2))).strip()
        if not 题 or 链 in 见过:
            continue
        见过.add(链)
        if not 链.startswith("http"):
            链 = "https://www.anthropic.com" + 链
        mt = re.search(r"<time>([^<]+)</time>", blk)
        时 = mt.group(1).strip() if mt else ""   # 形如 Dec 21, 2026
        ms = (re.search(r'class="[^"]*W1FydW_summary"[^>]*>(.*?)</p>', blk, re.S)
              or re.search(r'class="[^"]*W1FydW_featuredSummary"[^>]*>(.*?)</p>',
                           blk, re.S))
        摘 = ""
        if ms:
            摘 = re.sub(r"\s+", " ",
                        html.unescape(re.sub(r"<[^>]+>", "", ms.group(1)))).strip()[:160]
        条.append({"源": "Anthropic", "标题": 题[:120], "链接": 链,
                  "时间": 时, "摘要": 摘})
    return 条, None


def 抓DeepSeek():
    """官网更新日志页（无 RSS）：<h2 id="date-YYYY-MM-DD"> + <h3 id=...>标题</h3>。"""
    try:
        raw = _取html("https://api-docs.deepseek.com/updates")
    except Exception as e:
        return [], f"DeepSeek 抓取失败: {e}"
    段们 = re.split(r'<h2[^>]*id="date-(\d{4}-\d{2}-\d{2})"[^>]*>', raw)
    条 = []
    for i in range(1, len(段们) - 1, 2):
        日期, sec = 段们[i], 段们[i + 1]
        if 日期太旧(日期):
            continue
        for m in re.finditer(r'<h3[^>]*id="([^"]+)"[^>]*>(.*?)<a', sec, re.S):
            题 = html.unescape(re.sub(r"<[^>]+>", "", m.group(2))).strip()
            if not 题:
                continue
            条.append({"源": "DeepSeek", "标题": f"{日期[5:]} {题}"[:120],
                      "链接": "https://api-docs.deepseek.com/updates",
                      "时间": 日期})
    return 条, None


# ---------- 一手源（接口，不用 RSS） ----------

# 论文 / 仓库这类源更新慢（周末 arXiv 不发），窗口放宽
长窗口 = 72


def _取json(url, timeout=20):
    req = urllib.request.Request(url, headers={
        "User-Agent": "Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36",
        "Accept": "application/json,text/plain,*/*",
    })
    return json.loads(urllib.request.urlopen(req, timeout=timeout).read().decode("utf-8", "replace"))


def 抓arxiv():
    """arXiv cs.AI 最新投稿（API，RSS 周末是空的）。"""
    url = ("https://export.arxiv.org/api/query?search_query=cat:cs.AI"
           "&sortBy=submittedDate&sortOrder=descending&max_results=40")
    try:
        raw = urllib.request.urlopen(urllib.request.Request(
            url, headers={"User-Agent": "Mozilla/5.0 (Linux; Android 14)"}), timeout=25
        ).read().decode("utf-8", "replace")
    except Exception as e:
        return [], f"arXiv 抓取失败: {e}"
    条 = []
    for blk in re.findall(r"<entry>.*?</entry>", raw, re.S)[:40]:
        题 = re.search(r"<title>(.*?)</title>", blk, re.S)
        链 = re.search(r"<id>(.*?)</id>", blk, re.S)
        时 = re.search(r"<published>(.*?)</published>", blk, re.S)
        摘 = re.search(r"<summary>(.*?)</summary>", blk, re.S)
        if not 题:
            continue
        if 时 and 太旧(时.group(1), 长窗口):
            continue
        条.append({
            "源": "arXiv cs.AI",
            "标题": re.sub(r"\s+", " ", 题.group(1)).strip()[:120],
            "链接": 链.group(1).strip() if 链 else "",
            "时间": 时.group(1).strip() if 时 else "",
            "摘要": re.sub(r"\s+", " ", 摘.group(1)).strip()[:160] if 摘 else "",
        })
    return 条[:8], None


def 抓hf论文():
    """HF 每日论文（走 hf-mirror，huggingface.co 直连不通）。"""
    try:
        arr = _取json("https://hf-mirror.com/api/daily_papers?limit=25")
    except Exception as e:
        return [], f"HF 每日论文抓取失败: {e}"
    条 = []
    for it in arr:
        pp = it.get("paper") or it
        题 = (pp.get("title") or it.get("title") or "").strip()
        if not 题:
            continue
        时 = pp.get("submittedOnDailyAt") or pp.get("publishedAt") or ""
        if 时 and 太旧(时, 长窗口):
            continue
        pid = pp.get("id") or ""
        条.append({
            "源": "HF 每日论文",
            "标题": re.sub(r"\s+", " ", 题)[:120],
            "链接": ("https://arxiv.org/abs/" + pid) if pid else "",
            "时间": 时,
            "摘要": re.sub(r"\s+", " ", pp.get("summary") or "")[:160],
        })
    return 条[:8], None


def 抓hn():
    """Hacker News 首页（Algolia 接口），只留 AI 相关的。"""
    try:
        d = _取json("https://hn.algolia.com/api/v1/search?tags=front_page&hitsPerPage=40")
    except Exception as e:
        return [], f"Hacker News 抓取失败: {e}"
    条 = []
    for h in d.get("hits", []):
        题 = re.sub(r"\s+", " ", h.get("title") or "").strip()
        if not 题 or not KEYWORDS.search(题):
            continue
        时 = h.get("created_at") or ""
        if 时 and 太旧(时, 长窗口):
            continue
        链 = h.get("url") or ("https://news.ycombinator.com/item?id=%s" % h.get("objectID", ""))
        条.append({
            "源": "Hacker News",
            "标题": 题[:120],
            "链接": 链,
            "时间": 时,
            "摘要": f"{h.get('points', 0)} 赞 · {h.get('num_comments', 0)} 评论",
        })
    return 条[:8], None


def 抓gh新库():
    """GitHub 最近新建的 AI 相关项目（star 高的）。"""
    起 = (datetime.now() - timedelta(days=2)).strftime("%Y-%m-%d")
    q = urllib.parse.quote(f"created:>{起} stars:>30")
    url = f"https://api.github.com/search/repositories?q={q}&sort=stars&order=desc&per_page=30"
    try:
        d = _取json(url, timeout=25)
    except Exception as e:
        return [], f"GitHub 新库抓取失败: {e}"
    条 = []
    for it in d.get("items", []):
        名 = it.get("full_name") or ""
        述 = re.sub(r"\s+", " ", it.get("description") or "").strip()
        if not 名 or not KEYWORDS.search(名 + " " + 述):
            continue
        条.append({
            "源": "GitHub 新库",
            "标题": f"{名}：{述}"[:120] if 述 else 名[:120],
            "链接": it.get("html_url") or "",
            "时间": it.get("created_at") or "",
            "摘要": f"{it.get('stargazers_count', 0)} star · {it.get('language') or '—'}",
        })
    return 条[:8], None


# 官方仓库的 Release 订阅（Atom），盯 AI 工具链更新
GH发布源 = [
    ("GitHub 发布 · openai/codex", "https://github.com/openai/codex/releases.atom"),
    ("GitHub 发布 · claude-code", "https://github.com/anthropics/claude-code/releases.atom"),
    ("GitHub 发布 · ollama", "https://github.com/ollama/ollama/releases.atom"),
    ("GitHub 发布 · transformers", "https://github.com/huggingface/transformers/releases.atom"),
]


def 抓gh发布():
    条, 错 = [], []
    for name, url in GH发布源:
        got, err = 抓源(name, url, False, 窗口=长窗口, 要关键词=False)   # 标题是版本号，不过关键词
        if err:
            错.append(err)
        留 = 0
        for it in got:
            if it.get("时间") and 太旧(it["时间"], 长窗口):
                continue
            it["标题"] = f"{name.split('·')[-1].strip()} 发新版本 {it['标题']}"[:120]
            条.append(it)
            留 += 1
            if 留 >= 1:        # 一个仓库只报最新一版，不然 codex 一天刷十条 alpha 霸屏
                break
    return 条[:8], ("；".join(错) if 错 else None)


def 调模型(条, 条数, 时段名):
    行 = []
    for i, it in enumerate(条, 1):
        尾 = (" —— " + it["摘要"]) if it.get("摘要") else ""
        标 = ("国内" if it["源"] in 国内源 else "国外") + \
             (" · 官方" if it["源"] in 官方源 else " · 第三方")
        行.append(f"[{i}] {it['源']}（{标}） | {it['标题']}{尾}")
    prompt = PROMPT.format(n=条数, src="\n".join(行))
    url = cfg("ENDPOINT").rstrip("/") + "/chat/completions"
    body = json.dumps({
        "model": cfg("MODEL"),
        "messages": [{"role": "user", "content": prompt}],
        "max_tokens": 5000,
        "temperature": 0.3,
    }).encode()
    req = urllib.request.Request(url, data=body, headers={
        "Content-Type": "application/json",
        "Authorization": "Bearer " + cfg("API_KEY"),
    })
    # reasoning 吃满额度时 content 会是空的，重试一次
    正文 = ""
    for 第 in range(2):
        r = json.loads(urllib.request.urlopen(req, timeout=120).read())
        正文 = r["choices"][0]["message"].get("content", "").strip()
        if 正文:
            return 正文
        log(f"模型返回空 content（第 {第 + 1} 次）")
    return 正文


def 降级稿(条):
    行 = []
    for i, it in enumerate(条[:20], 1):
        行.append(f"· {it['标题']}（{it['源']}）[{i}]")
    return "【模型没连上，先发标题版】\n" + "\n".join(行)


# ---------- 通知 & 落盘 ----------

def 发通知(标题, 内容):
    r = subprocess.run([
        "termux-notification", "--id", NOTIFY_ID, "--channel", CHANNEL,
        "--title", 标题, "--content", 内容,
        "--priority", "high", "--sound", "--vibrate", "0,200,120,200",
        "--icon", "article",
        "--button1", "看全文",
        "--button1-action",
        "bash -l -c 'termux-open-url http://127.0.0.1:8080/#/%E6%97%A9%E6%8A%A5'",
    ], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip() or "termux-notification 失败")


def 落盘(时段名, 标题, 正文, 材料=None):
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    p = OUT_DIR / f"{datetime.now():%Y-%m-%d}-{时段名}.md"
    p.write_text(f"# {标题}\n\n{正文}\n", encoding="utf-8")
    if 材料:
        # 材料 json 给面板详情用：编号跟正文里的 [n] 对得上
        料 = [{"编号": i, "源": it["源"], "标题": it["标题"],
              "链接": it.get("链接", ""), "摘要": it.get("摘要", ""),
              "时间": it.get("时间", "")}
             for i, it in enumerate(材料, 1)]
        p.with_suffix(".json").write_text(
            json.dumps(料, ensure_ascii=False, indent=1), encoding="utf-8")
    return p


# ---------- 主流程 ----------

def 跑一次(slot=None, dry=False):
    now = datetime.now()
    if slot is None:
        slot = next((s for s, v in SLOTS.items() if now.strftime("%H:%M") >= v[1]), "morning")
    时段名, 时刻, 条数 = SLOTS[slot]

    STATE.mkdir(parents=True, exist_ok=True)
    try:
        去重库 = set(json.loads(SEEN.read_text(encoding="utf-8")))
    except Exception:
        去重库 = set()

    条, 报错 = 抓全部(去重库)
    for e in 报错:
        log(e)
    if not 条:
        log("所有源都没抓到新内容，跳过")
        return False

    # 每个源最多留 8 条，避免某一家刷屏
    计数, 精选 = {}, []
    for it in 条:
        计数[it["源"]] = 计数.get(it["源"], 0) + 1
        if 计数[it["源"]] <= 8:
            精选.append(it)

    if dry:
        print(f"抓到 {len(条)} 条（去重后），筛选后 {len(精选)} 条")
        for it in 精选[:15]:
            print(" ", it["源"], "|", it["标题"][:60])
        return True

    模型成功 = True
    try:
        正文 = 调模型(精选, 条数, 时段名)
        if len(正文) < 40:
            raise RuntimeError("模型返回为空或太短")
    except Exception as e:
        log(f"模型失败，走降级稿: {e}")
        正文 = 降级稿(精选)
        模型成功 = False

    标题 = f"AI{时段名}报 · {now:%m月%d日}"
    内容 = 标题 + "\n\n" + 正文
    try:
        发通知(标题, 正文 if len(正文) < 1500 else 正文[:1500] + "\n…（全文见文件）")
    except Exception as e:
        log(f"通知失败: {e}")
    文件 = 落盘(时段名, 标题, 正文, 精选)

    # 记已发：只记这次真正给了模型的那些链接，最多留 400 条
    if 模型成功:   # 降级稿只是标题堆，不占去重库，下一时段还能正经发
        新库 = list(去重库) + [it["key"] for it in 精选]
        SEEN.write_text(json.dumps(新库[-400:], ensure_ascii=False), encoding="utf-8")
    (STATE / f".sent-{now:%Y%m%d}-{slot}").write_text(str(now), encoding="utf-8")
    log(f"{标题} 已发，抓 {len(条)} 筛 {len(精选)}，落盘 {文件.name}")
    # 落盘后后台预抓每条原文、外文翻成中文，写回同名 .json；
    # 面板打开直读，不用点一次联一次网、调一次模型。
    try:
        subprocess.Popen([sys.executable, str(Path(__file__).with_name("备正文.py")),
                          (OUT_DIR / 文件.name).name],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True)
    except Exception as e:
        log(f"后台备正文没起来: {e}")
    return True


if __name__ == "__main__":
    args = sys.argv[1:]
    if "--list" in args:
        跑一次(dry=True)
    elif "--slot" in args:
        跑一次(slot=args[args.index("--slot") + 1])
    else:
        跑一次()
