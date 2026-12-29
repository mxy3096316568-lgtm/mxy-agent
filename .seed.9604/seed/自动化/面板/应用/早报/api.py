# -*- coding: utf-8 -*-
"""早报接口

    /api/早报/列表              今天这两份（早/晚，?全=1 才回全部）
    /api/早报/详情?文件=xxx.md   一份早报的分段内容

数据源就是 自动化/AI早报/ai早报.py 落盘的那些 md 文件（02-文档/AI早报/），
不重复实现任何抓取/模型逻辑。
"""

import datetime
import json
import re
import urllib.parse
from pathlib import Path

ROUTES = {}

文档目录 = Path("/sdcard/MXY/02-文档/AI早报")
时段序 = {"早": 0, "午": 1, "晚": 2}


def _一份(f):
    """文件名形如 2026-12-26-早.md"""
    名 = f.stem
    边 = 名.rsplit("-", 1)
    日期 = 边[0]
    时段 = 边[1] if len(边) > 1 else ""
    st = f.stat()
    return {"文件": f.name, "日期": 日期, "时段": 时段,
            "大小": st.st_size, "时间戳": st.st_mtime}


def 列表(q):
    """只回今天的早/晚两份，第二天自然就没了（页面靠签名变化自动刷新）。"""
    今日 = datetime.date.today().strftime("%Y-%m-%d")
    if not 文档目录.is_dir():
        return {"条": [], "今日": 今日}
    们 = [_一份(f) for f in 文档目录.glob("*.md")]
    # 老的「午报」不再算：只认真早 / 晚两份
    们 = [x for x in 们 if x["时段"] in ("早", "晚")]
    if (q.get("全") or "") != "1":
        们 = [x for x in 们 if x["日期"] == 今日]
    们.sort(key=lambda x: (x["日期"], 时段序.get(x["时段"], 9)))
    return {"条": 们, "今日": 今日}


def 详情(q):
    名 = (q.get("文件") or "").strip()
    名 = Path(urllib.parse.unquote(名)).name
    f = 文档目录 / 名
    if not 名.endswith(".md") or not f.is_file() or f.parent != 文档目录:
        return {"错误": "没有这份早报"}
    原 = f.read_text(encoding="utf-8", errors="replace")

    # 材料 json（同名的 .json，编号对应正文里的 [n]）
    料表 = {}
    jf = f.with_suffix(".json")
    if jf.is_file():
        try:
            for x in json.loads(jf.read_text(encoding="utf-8")):
                料表[x.get("编号")] = x
        except Exception:
            料表 = {}

    标题 = ""
    段们 = []
    for 行 in 原.splitlines():
        行 = 行.strip()
        if not 行:
            continue
        if 行.startswith("# "):
            标题 = 行[2:].strip()
            continue
        m = re.match(r"^【(.+?)】$", 行)
        if m:
            段们.append({"段": m.group(1), "条": []})
            continue
        if 行.startswith("·"):
            文 = 行.lstrip("·").strip()
            来源 = ""
            编号们 = []
            # 先抠句尾的 [3] / [3,7] / 〔3〕
            m = re.search(r"[\[〔]\s*([0-9０-９][0-9０-９\s,，、→>＝=-]*)\s*[\]〕]\s*$", 文)
            if m:
                编号们 = []
                for x in re.findall(r"[0-9０-９]+", m.group(1)):
                    x = int("".join(chr(ord(c) - 0xFEE0) if "０" <= c <= "９" else c
                                    for c in x))
                    if x not in 编号们:
                        编号们.append(x)
                文 = 文[:m.start()].strip()
            m = re.search(r"[（(]([^（）()]{1,20})[）)]\s*$", 文)
            if m:
                来源 = m.group(1).strip()
                文 = 文[:m.start()].strip()
            料 = [料表[k] for k in 编号们 if k in 料表]
            if not 料 and 编号们:
                # 编号对不上 json 时至少给个空壳，别让点开没反应
                料 = [{"编号": k, "源": "", "标题": "", "链接": "", "摘要": ""}
                      for k in 编号们]
            if not 段们:
                段们.append({"段": "要闻", "条": []})
            段们[-1]["条"].append({"文": 文, "源": 来源, "料": 料})
    if not 标题:
        标题 = 名.replace(".md", "")
    return {"文件": 名, "标题": 标题, "段": 段们, "_一份": _一份(f)}


# ---------- 原文正文（按需抓 + 英文自动翻中文，结果缓存） ----------

import hashlib
import html as _html
import time
import urllib.request

CFG = Path("/sdcard/MXY/配置/config.txt")
正文缓存 = Path.home() / ".mxy/ai-daily/正文"
UA = ("Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/122.0 Mobile Safari/537.36")
垃圾句 = ("sign up", "subscribe", "newsletter", "follow us", "all rights reserved",
         "cookie", "privacy policy", "terms of use", "share this", "advertisement",
         "click here", "read more", "skip to", "© ", "登录", "注册", "扫码", "关注我们",
         "免责声明", "版权声明", "原标题", "责任编辑")


def _cfg(key):
    try:
        m = re.search(rf"^\s*{key}\s*=\s*(.+)$", CFG.read_text(encoding="utf-8"), re.M)
        return m.group(1).strip() if m else ""
    except Exception:
        return ""


def _是中文(s):
    c = len(re.findall(r"[\u4e00-\u9fff]", s))
    return c >= 8 and c * 4 >= len(re.sub(r"\s", "", s))


def _抓文(链接):
    头 = {"User-Agent": UA,
          "Accept": "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8",
          "Accept-Language": "zh-CN,zh;q=0.9,en-US;q=0.8,en;q=0.7"}
    try:
        from urllib.parse import urlsplit as _us
        u = _us(链接)
        头["Referer"] = u.scheme + "://" + u.netloc + "/"
    except Exception:
        pass
    req = urllib.request.Request(链接, headers=头)
    r = urllib.request.urlopen(req, timeout=25)
    码 = r.headers.get_content_charset() or "utf-8"
    raw = r.read().decode(码, "replace")
    # 只留主体
    m = re.search(r"<article\b.*?</article>", raw, re.S)
    主体 = m.group(0) if m and len(m.group(0)) > 800 else raw
    主体 = re.sub(r"<(script|style|nav|footer|header|aside|form|noscript|svg)\b.*?</\1>",
                  " ", 主体, flags=re.S | re.I)
    段 = []
    已见 = set()
    for p in re.findall(r"<p[^>]*>(.*?)</p>", 主体, re.S | re.I):
        t = _html.unescape(re.sub(r"<[^>]+>", " ", p))
        t = re.sub(r"\s+", " ", t).strip()
        if len(t) < 45:
            continue
        低 = t.lower()
        if any(k in 低 for k in 垃圾句) and len(t) < 160:
            continue
        if t in 已见:
            continue
        已见.add(t)
        段.append(t)
    return 段


def _译(标题, 段):
    url = _cfg("ENDPOINT").rstrip("/") + "/chat/completions"
    料 = "原文标题：%s\n\n正文：\n%s" % (标题, "\n\n".join(段))
    prompt = ("把下面这篇英文报道翻译成通顺的中文。第一行输出 `# 译标题：<中文标题>`，"
              "后面按原文分段逐段翻译成中文，段之间空一行。只输出译文，不要总结、"
              "不要解释、不要加开场白。\n\n" + 料[:4000])
    body = json.dumps({"model": _cfg("MODEL"),
                       "messages": [{"role": "user", "content": prompt}],
                       "max_tokens": 4500, "temperature": 0.2}).encode()
    req = urllib.request.Request(url, data=body, headers={
        "Content-Type": "application/json", "Authorization": "Bearer " + _cfg("API_KEY")})
    for _ in range(2):
        try:
            r = json.loads(urllib.request.urlopen(req, timeout=180).read())
            t = (r["choices"][0]["message"].get("content") or "").strip()
            if t:
                return t
        except Exception:
            continue
    return ""


def 备一条(链接, 标题="", 摘要=""):
    """抓原文 → 不是中文就翻成中文。早报脚本落盘后在后台预跑这个，面板直接读结果。"""
    try:
        段 = _抓文(链接)
    except Exception as e:
        return {"错误": "抓不到正文：%s" % str(e)[:60], "标题": 标题}
    if not 段:
        if 摘要:
            return {"段": [摘要], "正文": 摘要, "译": False, "摘要": 摘要,
                    "只摘要": True, "标题": 标题}
        return {"错误": "这个页面里没找到正文（没抓到正文）", "标题": 标题}
    全文 = "\n".join(段)
    译 = False
    if not _是中文(全文):
        译 = True
        译稿 = _译(标题, 段)
        if 译稿:
            行们 = [x.strip() for x in 译稿.split("\n")]
            新题 = ""
            if 行们 and 行们[0].startswith("# "):
                新题 = re.sub(r"^#\s*(译标题[:：]\s*)?", "", 行们[0]).strip()
                行们 = 行们[1:]
            新段 = [x for x in 行们 if x]
            if 新段:
                段 = 新段
            if 新题:
                标题 = 新题
    return {"段": 段, "正文": "\n\n".join(段), "译": 译, "摘要": 摘要, "标题": 标题}


def 正文(q):
    名 = Path(urllib.parse.unquote((q.get("文件") or "").strip())).name
    号 = (q.get("编号") or "").strip()
    链接 = (q.get("链接") or "").strip()
    f = 文档目录 / 名
    jf = f.with_suffix(".json")
    标题 = ""
    摘要 = ""
    预留 = None
    if jf.is_file():
        try:
            for x in json.loads(jf.read_text(encoding="utf-8")):
                if str(x.get("编号")) == 号:
                    链接 = 链接 or (x.get("链接") or "")
                    标题 = x.get("标题") or ""
                    摘要 = x.get("摘要") or ""
                    if isinstance(x.get("正文"), list) and x["正文"]:
                        预留 = x
                    break
        except Exception:
            pass
    # 早报脚本已经预抓+预译好了 → 直接用，不联网、不调模型
    if 预留 is not None:
        段 = 预留["正文"]
        return {"链接": 链接, "标题": 预留.get("译题") or 标题, "段": 段,
                "正文": "\n\n".join(段), "译": bool(预留.get("译")), "摘要": 摘要,
                "只摘要": bool(预留.get("只摘要")),
                "时间": int(预留.get("备完") or time.time()), "缓存": True}
    if not 链接:
        return {"错误": "这条没有原文链接"}
    键 = hashlib.md5(链接.encode()).hexdigest()[:16]
    正文缓存.mkdir(parents=True, exist_ok=True)
    cf = 正文缓存 / (键 + ".json")
    if cf.is_file():
        try:
            d = json.loads(cf.read_text(encoding="utf-8"))
            d["缓存"] = True
            return d
        except Exception:
            pass
    r = 备一条(链接, 标题, 摘要)
    if r.get("错误"):
        r.update({"链接": 链接, "标题": 标题})
        return r
    d = {"链接": 链接, "标题": r.get("标题") or 标题, "段": r["段"], "正文": r["正文"],
         "译": bool(r.get("译")), "摘要": 摘要, "时间": int(time.time())}
    if r.get("只摘要"):
        d["只摘要"] = True
    try:
        cf.write_text(json.dumps(d, ensure_ascii=False), encoding="utf-8")
    except Exception:
        pass
    return d


ROUTES = {"列表": 列表, "详情": 详情, "正文": 正文}
