# -*- coding: utf-8 -*-
"""面板卡片：和终端里的 MXY 说话。"""

import glob
import json
import os
import time

NAME = "聊天"
ICON = "💬"
DESC = "网页发消息、传图片，回答推回来"


_缓 = [0.0, ""]          # [算的时刻, 结果]：整解 10MB 要 0.17 秒，10 秒内不重算


def 摘要():
    """卡片上那行小字：最新会话里有效消息的条数。出错就不显示。"""
    try:
        if _缓[1] and time.time() - _缓[0] < 10:
            return _缓[1]
        files = glob.glob("/sdcard/MXY/.会话/*.json")
        if not files:
            return "还没说话"
        f = max(files, key=os.path.getmtime)
        with open(f, encoding="utf-8", errors="replace") as fp:
            d = json.load(fp)
        n = sum(1 for m in (d.get("消息") or [])
                if m.get("role") in ("user", "assistant")
                and isinstance(m.get("content"), str)
                and m["content"].strip() not in ("", "None"))
        值 = "共 %d 条" % n if n else "还没说话"
        _缓[0], _缓[1] = time.time(), 值
        return 值
    except Exception:
        return ""
