# -*- coding: utf-8 -*-
"""GitHub 好玩的 接口

    /api/好玩/列表            最近几天的 json（默认 7 天）
    /api/好玩/详情?文件=xxx   一天的详情（同 列表 里的一项）
"""

import datetime
import json
import urllib.parse
from pathlib import Path

ROUTES = {}

文档目录 = Path("/sdcard/MXY/02-文档/GitHub好玩的")


def _一份(f):
    st = f.stat()
    return {"文件": f.name, "日期": f.stem,
            "时间戳": st.st_mtime, "大小": st.st_size}


def 列表(q=None):
    if not 文档目录.is_dir():
        return {"条": [], "今日": datetime.date.today().strftime("%Y-%m-%d")}
    fs = sorted(文档目录.glob("*.json"), reverse=True)[:7]
    return {"条": [_一份(f) for f in fs],
            "今日": datetime.date.today().strftime("%Y-%m-%d")}


def 详情(q):
    名 = Path(urllib.parse.unquote((q.get("文件") or "").strip())).name
    f = 文档目录 / 名
    if not 名.endswith(".json") or not f.is_file() or f.parent != 文档目录:
        return {"错误": "没有这份"}
    try:
        组 = json.loads(f.read_text(encoding="utf-8"))
    except Exception as e:
        return {"错误": f"读不了：{e}"}
    return {"文件": f.name, "日期": f.stem, "组": 组}


ROUTES = {"列表": 列表, "详情": 详情}
