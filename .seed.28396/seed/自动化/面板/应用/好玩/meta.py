# -*- coding: utf-8 -*-
"""面板卡片：GitHub 好玩的（读 02-文档/GitHub好玩的/ 下的 json）。"""

import datetime
from pathlib import Path

NAME = "GitHub 好玩的"
顺序 = 4
从属 = "资讯"   # 挂在底栏「资讯」下面，不进「更多」页
ICON = "🔧"
DESC = "每天挑几个最近冒头的小项目"

文档目录 = Path("/sdcard/MXY/02-文档/GitHub好玩的")


def 摘要():
    try:
        今日 = datetime.date.today().strftime("%Y-%m-%d")
        f = 文档目录 / f"{今日}.json"
        if f.is_file():
            import json
            n = len(json.loads(f.read_text(encoding="utf-8")))
            t = datetime.datetime.fromtimestamp(f.stat().st_mtime)
            return f"今天 {n} 个 · 最新 {t:%H:%M}"
        all_ = sorted(文档目录.glob("*.json"))
        if all_:
            return f"今天还没出 · 上次 {all_[-1].name[:10]}"
        return "还没跑过"
    except Exception:
        return ""
