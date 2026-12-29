#!/usr/bin/env python3
"""把 PNG 打成终端 ASCII 图，用来看渲染结果对不对。

用法：
  python3 自动化/看图/ascii.py 图.png               # 自动取非背景包围盒，宽 110
  python3 自动化/看图/ascii.py 图.png 80            # 指定宽 80
  python3 自动化/看图/ascii.py 图.png 80 crop       # 不裁包围盒，整图缩

为什么要有它：Termux 里看不到图，AI 只能靠字符画判断「枪有没有画出来、比例对不对」。
亮度按包围盒内的实际范围自动拉伸，暗图也能看清；背景取左上角像素。

之前这段逻辑在对话里手写了六遍，所以固化到这里。
"""
import sys
from PIL import Image

RAMP = " .:-=+*#%@"


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    path = sys.argv[1]
    cols = int(sys.argv[2]) if len(sys.argv) > 2 else 110
    no_crop = len(sys.argv) > 3 and sys.argv[3] == "crop"

    im = Image.open(path).convert("RGB")
    w, h = im.size
    bg = im.getpixel((0, 0))
    px = im.load()

    if no_crop:
        box = (0, 0, w, h)
    else:
        xs = []
        ys = []
        for y in range(0, h, max(1, h // 400)):
            for x in range(0, w, max(1, w // 400)):
                if px[x, y] != bg:
                    xs.append(x)
                    ys.append(y)
        if not xs:
            print("整张图都是背景色 %s，没有内容" % (bg,))
            return 2
        box = (min(xs), min(ys), max(xs) + 1, max(ys) + 1)
    print("尺寸 %dx%d  包围盒 %s  背景 %s" % (w, h, box, bg))

    crop = im.crop(box)
    cw, ch = crop.size
    rows = max(4, int(cols * ch / cw * 0.5))
    small = crop.resize((cols, rows))

    lum = []
    for y in range(rows):
        for x in range(cols):
            r, g, b = small.getpixel((x, y))
            lum.append((r * 3 + g * 5 + b * 2) // 10)
    lo, hi = min(lum), max(lum)
    span = max(1, hi - lo)
    print("亮度 %d..%d" % (lo, hi))

    for y in range(rows):
        line = []
        for x in range(cols):
            v = (lum[y * cols + x] - lo) * 10 // span
            line.append(RAMP[min(9, max(0, v))])
        print("".join(line))
    return 0


if __name__ == "__main__":
    sys.exit(main())
