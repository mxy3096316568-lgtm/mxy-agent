#!/usr/bin/env python3
"""早报落盘后预热：把每条原文正文抓下来存好，外文的自动翻成中文。

用法：python3 预热正文.py <文件名>     # 例：2026-12-26-早.md
被 自动化/AI早报/ai早报.py 每次落盘后自动拉起（后台跑，不拖慢发通知）。
缓存跟面板 /api/早报/正文 共用：~/.mxy/ai-daily/正文/<md5(链接)>.json
"""
import importlib.util
import json
import sys
from pathlib import Path

API = Path("/sdcard/MXY/自动化/面板/应用/早报/api.py")
LOG = Path.home() / ".mxy/ai-daily/预热.log"


def log(msg):
    try:
        LOG.parent.mkdir(parents=True, exist_ok=True)
        with LOG.open("a", encoding="utf-8") as f:
            f.write("[%s] %s\n" % (__import__("time").strftime("%F %T"), msg))
    except Exception:
        pass


def 装模块():
    spec = importlib.util.spec_from_file_location("zaobao_api", API)
    m = importlib.util.module_from_spec(spec)
    sys.modules["zaobao_api"] = m
    spec.loader.exec_module(m)
    return m


def main():
    名 = sys.argv[1] if len(sys.argv) > 1 else ""
    if not 名:
        print(__doc__)
        return 1
    m = 装模块()
    jf = (m.文档目录 / 名).with_suffix(".json")
    if not jf.is_file():
        log("%s 没有材料 json，跳过" % 名)
        return 1
    try:
        条们 = json.loads(jf.read_text(encoding="utf-8"))
    except Exception as e:
        log("%s json 读不动: %s" % (名, e))
        return 1
    ok = 印 = 0
    for x in 条们:
        链接 = (x.get("链接") or "").strip()
        if not 链接:
            continue
        try:
            d = m.正文({"文件": 名, "编号": str(x.get("编号")), "链接": 链接})
        except Exception as e:
            log("%s #%s 抓取异常: %s" % (名, x.get("编号"), e))
            continue
        if d.get("错误"):
            log("%s #%s %s" % (名, x.get("编号"), d["错误"]))
        elif d.get("只摘要"):
            印 += 1
        elif d.get("段"):
            ok += 1
    log("%s 预热完成：正文 %d 条，只有摘要 %d 条" % (名, ok, 印))
    return 0


if __name__ == "__main__":
    sys.exit(main())
