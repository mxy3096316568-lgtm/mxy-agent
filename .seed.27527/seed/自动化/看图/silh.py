#!/usr/bin/env python3
"""把 PNG 打成「占位轮廓图」：只看形状，不看明暗。

用法：
  python3 自动化/看图/silh.py 图.png            # 宽 100 字符，自动裁包围盒
  python3 自动化/看图/silh.py 图.png 60         # 指定宽

背景取左上角像素，字符格按占比画：' ' 空 / '.' <30% / '+' <70% / '#' 实心。
字符是高的（约 1:2），所以纵向格子数按 half 压缩，比例才不会拉长。

为什么要有它：亮度图看不清比例，轮廓图能立刻看出「枪管够不够长、握把有没有歪」。
"""
import sys
from PIL import Image


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    path = sys.argv[1]
    cols = int(sys.argv[2]) if len(sys.argv) > 2 else 100

    im = Image.open(path).convert("RGB")
    w, h = im.size
    px = im.load()
    bg = px[0, 0]

    xs = []
    ys = []
    for y in range(h):
        for x in range(w):
            if px[x, y] != bg:
                xs.append(x)
                ys.append(y)
    if not xs:
        print("整张图都是背景色")
        return 1
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    cw = x1 - x0 + 1
    ch = y1 - y0 + 1
    print("尺寸 %dx%d  包围盒 (%d, %d, %d, %d)  内容 %dx%d" % (w, h, x0, y0, x1, y1, cw, ch))

    rows = max(4, int(cols * ch / cw * 0.5))
    for ry in range(rows):
        line = []
        for rx in range(cols):
            ax0 = x0 + rx * cw // cols
            ax1 = x0 + max(rx + 1, (rx + 1) * cw // cols)
            ay0 = y0 + ry * ch // rows
            ay1 = y0 + max(ry + 1, (ry + 1) * ch // rows)
            hit = 0
            tot = 0
            for y in range(ay0, ay1):
                for x in range(ax0, ax1):
                    tot += 1
                    if px[x, y] != bg:
                        hit += 1
            r = hit / tot if tot else 0.0
            line.append(" " if r < 0.05 else ("." if r < 0.30 else ("+" if r < 0.70 else "#")))
        print("".join(line))
    return 0


if __name__ == "__main__":
    sys.exit(main())
