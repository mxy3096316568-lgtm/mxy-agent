#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""给一份早报的「材料 json」预先把每条原文正文抓好、外文翻成中文，写回 json。

用法：
    python3 备正文.py              # 补当天最新那一份
    python3 备正文.py <文件名.md>   # 补指定那一份（也认 2026-12-26-早.json）
由 定时.sh 在早报落盘后丢后台跑；也可以手动跑补旧的。

写进 json 的字段：正文(段落list) / 译(bool) / 译题 / 只摘要(bool) / 备完(时间戳)。
面板 早报/api.py 的 正文() 一看 json 里已有「正文」就直接用，不联网不调模型。
"""
import hashlib
import json
import re
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

OUT_DIR = Path("/sdcard/MXY/02-文档/AI早报")
API = Path("/sdcard/MXY/自动化/面板/应用/早报/api.py")
缓存目录 = Path.home() / ".mxy/ai-daily/正文"


def 载入api():
    import importlib.util
    spec = importlib.util.spec_from_file_location("zaobao_api", str(API))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def 键(链接):
    return hashlib.md5(链接.encode()).hexdigest()[:16]


def 备(api, it):
    if not isinstance(it.get("正文"), list) or not it.get("正文"):
        pass
    else:
        return "已备"
    链接 = (it.get("链接") or "").strip()
    if not 链接:
        return "无链接"
    标题 = it.get("标题") or ""
    摘要 = it.get("摘要") or ""
    # 本地已有缓存就直接搬过来，不重新抓、不重新翻
    cf = 缓存目录 / (键(链接) + ".json")
    if cf.is_file():
        try:
            d = json.loads(cf.read_text(encoding="utf-8"))
            段 = d.get("段")
            if isinstance(段, list) and 段:
                正文写(it, 段, bool(d.get("译")), d.get("标题") or 标题,
                      bool(d.get("只摘要")))
                return "缓存"
        except Exception:
            pass
    r = api.备一条(链接, 标题, 摘要)
    if r.get("错误"):
        return "失败:" + str(r["错误"])[:30]
    正文写(it, r.get("段") or [], bool(r.get("译")), r.get("标题") or 标题,
          bool(r.get("只摘要")))
    return "译" if r.get("译") else ("只摘要" if r.get("只摘要") else "抓")


def 正文写(it, 段, 译, 标题, 只摘要):
    it["正文"] = 段
    it["译"] = bool(译)
    if 译 and 标题:
        it["译题"] = 标题
    if 只摘要:
        it["只摘要"] = True
    else:
        it.pop("只摘要", None)
    it["备完"] = int(time.time())


def 跑(名=None):
    文件 = None
    if 名:
        p = Path(名)
        文件 = p if p.is_absolute() else OUT_DIR / p
        if 文件.suffix == ".md":
            文件 = 文件.with_suffix(".json")
        else:
            文件 = 文件.with_suffix(".json")
    else:
        们 = sorted(OUT_DIR.glob("*.json"), key=lambda f: f.stat().st_mtime, reverse=True)
        文件 = 们[0] if 们 else None
    if not 文件 or not 文件.is_file():
        print("没有这份材料 json：", 名)
        return 1
    料 = json.loads(文件.read_text(encoding="utf-8"))
    api = 载入api()
    # 只备正文里真正引用到的那些条（md 里写 [n] 的），没引用的不抓不翻 —— 省模型钱
    md = 文件.with_suffix(".md")
    要 = None
    if md.is_file():
        要 = set(int(x) for x in re.findall(r"\[(\d+)", md.read_text(encoding="utf-8")))
    print(f"[{time.strftime('%F %T')}] 开始备 {文件.name}，共 {len(料)} 条"
          f"{'，引用 ' + str(len(要)) + ' 条' if 要 else ''}", flush=True)

    def 一条(idx):
        it = 料[idx]
        try:
            结果 = 备(api, it)
        except Exception as e:
            结果 = "异常:" + str(e)[:30]
        # 每条备完立刻落盘，中途被打断也不丢已备好的
        try:
            文件.write_text(json.dumps(料, ensure_ascii=False, indent=1), encoding="utf-8")
        except Exception:
            pass
        print(f"  [{idx+1}/{len(料)}] {结果} | {(it.get('标题') or '')[:40]}", flush=True)
        return 结果

    目标 = [i - 1 for i in sorted(要) if 1 <= i <= len(料)] if 要 else list(range(len(料)))
    with ThreadPoolExecutor(max_workers=3) as ex:
        list(ex.map(一条, 目标))
    print(f"[{time.strftime('%F %T')}] 备完 {文件.name}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(跑(sys.argv[1] if len(sys.argv) > 1 else None))
