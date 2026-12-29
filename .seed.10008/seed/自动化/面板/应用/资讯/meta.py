# -*- coding: utf-8 -*-
"""面板卡片：资讯（入口页，第一张卡是 AI 早报，以后可以往里加别的资讯源）。"""

import datetime
from pathlib import Path

NAME = "资讯"
顺序 = 4
ICON = "📰"
DESC = "早报 / 晚报 + 以后加的资讯入口"

文档目录 = Path("/sdcard/MXY/02-文档/AI早报")


def 摘要():
    try:
        今日 = datetime.date.today().strftime("%Y-%m-%d")
        fs = sorted(文档目录.glob(f"{今日}-*.md"))
        if fs:
            t = datetime.datetime.fromtimestamp(fs[-1].stat().st_mtime)
            return f"今天 {len(fs)} 份 · 最新 {t:%H:%M}"
        all_ = sorted(文档目录.glob("*.md"))
        if all_:
            return f"今天还没出 · 上次 {all_[-1].name[:10]}"
        return "还没有早报"
    except Exception:
        return ""
