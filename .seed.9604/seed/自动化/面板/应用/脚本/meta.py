# -*- coding: utf-8 -*-
"""面板卡片：Python 脚本（看现在有哪些 python 脚本在跑）。"""

NAME = "Python 脚本"
ICON = "🐍"
DESC = "正在跑的 + 定时任务 + 常用脚本"
顺序 = 9


def _取():
    import importlib.util
    import os
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), "api.py")
    spec = importlib.util.spec_from_file_location("api_脚本_meta", p)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m.取脚本()


def 摘要():
    try:
        n = len(_取())
        return "正在跑 %d 个" % n if n else "现在没有在跑"
    except Exception:
        return ""


def 推送签名(d):
    if not isinstance(d, dict):
        return d
    return [[x.get("pid"), x.get("名")] for x in (d.get("脚本") or [])]
