#!/usr/bin/env python3
"""桐庐每日天气播报：每天 06:00 抓一次天气，用通知发出来（带声音和震动）。

运行方式：
    python 每日天气.py            # 常驻，每天 6 点自己醒
    python 每日天气.py --now      # 立刻发一条，用来测效果
"""

import json
import subprocess
import sys
import time
from datetime import datetime, timedelta
from pathlib import Path

# 桐庐县城
LAT, LON = 29.7937, 119.6877
PLACE = "桐庐"
HOUR, MINUTE = 6, 0
RETRY_GAP = 300          # 抓失败后隔 5 分钟再试一次
NOTIFY_ID = "mxy-daily-weather"
CHANNEL = "weather"      # 专用通道，用户可在系统设置里单独给它高优先级
LOG = Path("/sdcard/MXY/03-临时/天气播报.log")
STAMP_DIR = Path("/sdcard/MXY/03-临时")


def 当天标记(now=None):
    """和 定时检查.sh 共用的「今天发过没」标记，避免重复发。"""
    return STAMP_DIR / f".weather-sent-{(now or datetime.now()):%Y%m%d}"

# WMO 天气代码 → 中文
WMO = {
    0: "晴", 1: "晴间多云", 2: "多云", 3: "阴",
    45: "雾", 48: "霜雾",
    51: "小毛毛雨", 53: "毛毛雨", 55: "大毛毛雨",
    56: "冻毛毛雨", 57: "强冻毛毛雨",
    61: "小雨", 63: "中雨", 65: "大雨",
    66: "冻雨", 67: "强冻雨",
    71: "小雪", 73: "中雪", 75: "大雪", 77: "米雪",
    80: "小阵雨", 81: "阵雨", 82: "强阵雨",
    85: "小阵雪", 86: "强阵雪",
    95: "雷阵雨", 96: "雷阵雨伴小冰雹", 99: "雷阵雨伴大冰雹",
}

# 穿衣提示：按最低气温给一句
def 穿衣提示(最低):
    if 最低 is None:
        return ""
    if 最低 >= 28:
        return "短袖就行，注意防暑"
    if 最低 >= 22:
        return "短袖合适"
    if 最低 >= 16:
        return "薄外套或长袖"
    if 最低 >= 10:
        return "外套 + 长袖"
    if 最低 >= 4:
        return "厚外套，早晚凉"
    return "羽绒服或厚棉衣，注意保暖"


def 日志(文字):
    try:
        LOG.parent.mkdir(parents=True, exist_ok=True)
        with LOG.open("a", encoding="utf-8") as f:
            f.write(f"[{datetime.now():%Y-%m-%d %H:%M:%S}] {文字}\n")
    except Exception:
        pass


def 抓天气():
    url = (
        "https://api.open-meteo.com/v1/forecast"
        f"?latitude={LAT}&longitude={LON}"
        "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
        "precipitation,weather_code,wind_speed_10m"
        "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
        "precipitation_probability_max,sunrise,sunset"
        "&timezone=Asia%2FShanghai&forecast_days=1"
    )
    r = subprocess.run(
        ["curl", "-fsS", "--max-time", "25", url],
        capture_output=True, text=True,
    )
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip() or "curl 失败")
    return json.loads(r.stdout)


def 组装文案(数据):
    cur = 数据.get("current", {})
    day = 数据.get("daily", {})

    def 取(容器, 键, 默认=None):
        v = 容器.get(键)
        if isinstance(v, list):
            return v[0] if v else 默认
        return 默认 if v is None else v

    代码 = 取(day, "weather_code")
    描述 = WMO.get(代码, f"代码{代码}")
    最高 = 取(day, "temperature_2m_max")
    最低 = 取(day, "temperature_2m_min")
    降雨 = 取(day, "precipitation_probability_max")
    现温 = cur.get("temperature_2m")
    体感 = cur.get("apparent_temperature")
    湿度 = cur.get("relative_humidity_2m")
    风 = cur.get("wind_speed_10m")
    日出 = 取(day, "sunrise", "")
    日落 = 取(day, "sunset", "")

    def 格式时间(s):
        return s.split("T")[1][:5] if isinstance(s, str) and "T" in s else ""

    行 = [f"{PLACE} · {datetime.now():%m月%d日} {描述}"]
    温度段 = []
    if 最低 is not None and 最高 is not None:
        温度段.append(f"{最低:.0f}~{最高:.0f}°C")
    if 现温 is not None:
        温度段.append(f"现在{现温:.0f}°")
    if 体感 is not None and 现温 is not None and abs(体感 - 现温) >= 2:
        温度段.append(f"体感{体感:.0f}°")
    if 温度段:
        行.append("  ".join(温度段))

    细节 = []
    if 降雨 is not None:
        细节.append(f"降水概率{降雨}%")
    if 湿度 is not None:
        细节.append(f"湿度{湿度}%")
    if 风 is not None:
        细节.append(f"风速{风:.0f}km/h")
    if 细节:
        行.append("  ".join(细节))

    if 日出 and 日落:
        行.append(f"日出{格式时间(日出)}  日落{格式时间(日落)}")

    提示 = 穿衣提示(最低)
    if 降雨 is not None and 降雨 >= 60:
        提示 += "，可能下雨带伞"
    if 提示:
        行.append(提示)

    return "\n".join(行)


def 发通知(标题, 内容):
    r = subprocess.run([
        "termux-notification",
        "--id", NOTIFY_ID,
        "--channel", CHANNEL,
        "--title", 标题,
        "--content", 内容,
        "--priority", "high",
        "--sound",
        "--vibrate", "0,400,200,400",
        "--icon", "wb_sunny",
    ], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip() or "termux-notification 失败")


def 播报一次(重试=True):
    for 次 in range(2 if 重试 else 1):
        try:
            数据 = 抓天气()
            内容 = 组装文案(数据)
            发通知(f"今日天气 · {PLACE}", 内容)
            日志(f"发送成功\n{内容}")
            return True
        except Exception as e:
            日志(f"第 {次 + 1} 次失败：{e}")
            if 次 == 0 and 重试:
                time.sleep(RETRY_GAP)
    return False


def 等到下一次六点():
    now = datetime.now()
    目标 = now.replace(hour=HOUR, minute=MINUTE, second=0, microsecond=0)
    if 目标 <= now:
        目标 += timedelta(days=1)
    return (目标 - now).total_seconds()


def 常驻():
    subprocess.run(["termux-wake-lock"], capture_output=True)
    try:
        日志("启动，等待 06:00")
        while True:
            秒 = 等到下一次六点()
            time.sleep(秒)
            播报一次()
            日志("完成一轮，等明天")
            time.sleep(90)      # 跳过当天这个时间点，避免同一分钟重复
    finally:
        subprocess.run(["termux-wake-unlock"], capture_output=True)


if __name__ == "__main__":
    if "--now" in sys.argv:
        sys.exit(0 if 播报一次(重试=False) else 1)
    常驻()