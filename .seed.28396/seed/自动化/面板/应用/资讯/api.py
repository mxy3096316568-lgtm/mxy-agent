# -*- coding: utf-8 -*-
"""资讯入口页接口：只报 AI 早报有没有更新，卡片摘要用。"""

import datetime
from pathlib import Path

文档目录 = Path("/sdcard/MXY/02-文档/AI早报")


好玩目录 = Path("/sdcard/MXY/02-文档/GitHub好玩的")


def 摘要(q=None):
    out = {"早报": "", "好玩": ""}
    try:
        今日0 = datetime.date.today().strftime("%Y-%m-%d")
        f0 = 好玩目录 / f"{今日0}.json"
        if f0.is_file():
            import json as _j
            n0 = len(_j.loads(f0.read_text(encoding="utf-8")))
            t0 = datetime.datetime.fromtimestamp(f0.stat().st_mtime)
            out["好玩"] = f"今天 {n0} 个 · 最新 {t0:%H:%M}"
        else:
            all0 = sorted(好玩目录.glob("*.json"))
            out["好玩"] = (f"今天还没出 · 上次 {all0[-1].name[:10]}"
                           if all0 else "还没跑过")
    except Exception:
        pass
    try:
        今日 = datetime.date.today().strftime("%Y-%m-%d")
        fs = sorted(文档目录.glob(f"{今日}-*.md"))
        if fs:
            t = datetime.datetime.fromtimestamp(fs[-1].stat().st_mtime)
            out["早报"] = f"今天 {len(fs)} 份 · 最新 {t:%H:%M}"
        else:
            all_ = sorted(文档目录.glob("*.md"))
            out["早报"] = (f"今天还没出 · 上次 {all_[-1].name[:10]}"
                           if all_ else "还没有早报")
    except Exception:
        pass
    return out


ROUTES = {"摘要": 摘要}
