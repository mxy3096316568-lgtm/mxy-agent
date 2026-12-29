# -*- coding: utf-8 -*-
"""面板卡片：AI 早报（读 02-文档/AI早报/ 下当天落盘的 md）。"""

import datetime
from pathlib import Path

NAME = "早报"
顺序 = 4   # 顶替原来的第 4 张卡片
从属 = "资讯"   # 挂在底栏「资讯」下面，不进「更多」页
ICON = "📰"
DESC = "每天早/晚两份 AI 早报"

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
