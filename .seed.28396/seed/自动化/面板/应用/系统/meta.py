# -*- coding: utf-8 -*-
NAME = "系统"
ICON = "⚙️"
DESC = "用量 · 电量 · 磁盘 · 内存"
顺序 = 3

_档表 = None


def _档(v, 步):
    """按显示精度取整，避免 1% 以内的小抖动反复推送。

    接口给的是 "20.9 G" / "34.0 °C" 这种带单位的字符串，
    所以先抠出开头的数字再取整。"""
    import re
    try:
        m = re.search(r"-?\d+(?:\.\d+)?", str(v))
        if not m:
            return None
        return round(float(m.group()) / 步) * 步
    except Exception:
        return None


def 推送签名(d):
    """状态和用量两个接口返回的结构不一样，分别归一化。"""
    if not isinstance(d, dict):
        return d
    if "电量" in d:
        b = d.get("电量") or {}
        return {
            "电": b.get("剩余"),                                  # 1% 一档
            "态": b.get("状态"),
            "温": _档(b.get("温度"), 5),                          # 5°C 一档
            "盘": _档((d.get("储存") or {}).get("可用"), 0.5),      # 0.5G 一档
            "存": _档((d.get("内存") or {}).get("可用"), 0.5),
        }
    if "今天" in d:
        套 = d.get("套餐") or {}
        return {
            "今天": _档((d.get("今天") or {}).get("积分"), 1),
            "昨天": _档((d.get("昨天") or {}).get("积分"), 1),
            "已用": _档(套.get("已用"), 1),
            "剩": _档(套.get("剩余"), 1),
            "本周": [[x.get("日期"), _档(x.get("积分"), 1)]
                     for x in (d.get("近7天") or [])],
        }
    return d
