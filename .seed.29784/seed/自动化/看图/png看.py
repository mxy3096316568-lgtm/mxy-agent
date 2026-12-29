#!/usr/bin/env python3
"""看 PNG 里到底画了什么（纯标准库，不装 Pillow）。

用法：
  python3 自动化/看图/png看.py 图片.png                # ASCII 缩略图 + 色彩统计
  python3 自动化/看图/png看.py 图片.png --格 8         # 缩小格子，看更多细节
  python3 自动化/看图/png看.py 图片.png --行 200       # 只打某一行附近
  python3 自动化/看图/png看.py 图片.png --色 FF0000    # 数某个颜色在哪儿
支持 8bit RGB/RGBA 非隔行 PNG（Godot/Java/ffmpeg 出的都是这种）。
"""
import sys, zlib, struct

CH = " .:-=+*#%@"


def read_png(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n', '不是 PNG'
    i, idat = 8, b''
    w = h = bd = ct = None
    while i < len(d):
        ln = struct.unpack('>I', d[i:i + 4])[0]
        typ = d[i + 4:i + 8]
        data = d[i + 8:i + 8 + ln]
        if typ == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', data[:10])
            if bd != 8 or ct not in (2, 6):
                raise SystemExit('只支持 8bit RGB/RGBA，这个文件 bd=%d ct=%d' % (bd, ct))
        elif typ == b'IDAT':
            idat += data
        elif typ == b'IEND':
            break
        i += 12 + ln
    bpp = 3 if ct == 2 else 4
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev, pos = [], bytearray(stride), 0
    for _ in range(h):
        f = raw[pos]; pos += 1
        line = bytearray(raw[pos:pos + stride]); pos += stride
        if f == 1:
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(line)
        prev = line
    return w, h, bpp, rows


def main():
    path = sys.argv[1]
    cell = 8
    line_no = -1
    want = None
    a = sys.argv[2:]
    for k in range(0, len(a) - 1):
        if a[k] == '--格':
            cell = int(a[k + 1])
        elif a[k] == '--行':
            line_no = int(a[k + 1])
        elif a[k] == '--色':
            v = a[k + 1].lstrip('#')
            want = (int(v[0:2], 16), int(v[2:4], 16), int(v[4:6], 16))

    w, h, bpp, rows = read_png(path)
    print('尺寸 %dx%d  bpp=%d' % (w, h, bpp))

    # 整体统计
    tot = nonblack = 0
    sr = sg = sb = 0
    for y in range(0, h, 2):
        r = rows[y]
        for x in range(0, w, 2):
            R, G, B = r[x * bpp], r[x * bpp + 1], r[x * bpp + 2]
            sr += R; sg += G; sb += B; tot += 1
            if R + G + B > 40:
                nonblack += 1
    print('平均色 (%d,%d,%d)  非黑占比 %.1f%%' % (sr / tot, sg / tot, sb / tot,
                                              100.0 * nonblack / tot))

    if want:
        cnt = 0
        grid = {}
        for y in range(h):
            r = rows[y]
            for x in range(w):
                R, G, B = r[x * bpp], r[x * bpp + 1], r[x * bpp + 2]
                if abs(R - want[0]) < 24 and abs(G - want[1]) < 24 and abs(B - want[2]) < 24:
                    cnt += 1
                    grid[(x * 20 // w, y * 12 // h)] = grid.get((x * 20 // w, y * 12 // h), 0) + 1
        print('色 %02X%02X%02X 命中 %d 像素，分布(20x12 网格)：' % (want + (cnt,)))
        for k2, v in sorted(grid.items(), key=lambda t: -t[1])[:12]:
            print('   格', k2, v)
        return

    if line_no >= 0:
        y = min(max(line_no, 0), h - 1)
        r = rows[y]
        for y2 in range(max(0, y - 6), min(h, y + 7)):
            r = rows[y2]
            s = ''.join('%02x%02x%02x ' % (r[x * bpp], r[x * bpp + 1], r[x * bpp + 2])
                        for x in range(0, w, w // 16))
            print('y=%4d %s' % (y2, s))
        return

    # ASCII 缩略图
    for gy in range(0, h, cell):
        line = ''
        for gx in range(0, w, cell):
            R = G = B = n = 0
            for y in range(gy, min(gy + cell, h)):
                r = rows[y]
                for x in range(gx, min(gx + cell, w)):
                    R += r[x * bpp]; G += r[x * bpp + 1]; B += r[x * bpp + 2]; n += 1
            lum = (0.3 * R + 0.6 * G + 0.1 * B) / n
            line += CH[min(9, int(lum / 26))]
        print(line)


if __name__ == '__main__':
    main()
