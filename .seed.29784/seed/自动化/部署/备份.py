#!/data/data/com.termux/files/usr/bin/python3
# -*- coding: utf-8 -*-
"""
备份：打包工作区和外部关键文件，用于换手机。

为什么用 Python 不用 zip 命令：Termux 默认没装 zip，装不装还得问你。
Python 自带 zipfile，够用。

用法：
  python3 备份.py            打包
  python3 备份.py --list     看已有备份
"""

import os
import sys
import zipfile
import datetime

WS = "/sdcard/MXY"
OUT = os.path.join(WS, "04-成品", "备份")
HOME = os.path.expanduser("~")

# 工作区里不打包的（太大或可重新生成）
WS_EXCLUDE_DIRS = {
    "安卓开发文档",    # 645MB 旧工具链文档，2026-12-13 已删；保留排除项防止以后同名目录混进包里
    "04-成品",         # 成品发布物，单独管
    "03-临时",         # 临时文件
}
WS_EXCLUDE_SUFFIX = (".zip",)


def human(n):
    for u in ["B", "KB", "MB", "GB"]:
        if n < 1024:
            return f"{n:.0f}{u}" if u == "B" else f"{n:.1f}{u}"
        n /= 1024
    return f"{n:.1f}TB"


def pack_workspace(dst):
    """打包 /sdcard/MXY，排除大目录"""
    added = skipped = 0
    with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for root, dirs, files in os.walk(WS):
            rel = os.path.relpath(root, WS)
            top = rel.split(os.sep)[0]

            if top in WS_EXCLUDE_DIRS:
                dirs[:] = []
                continue

            for f in files:
                if f.endswith(WS_EXCLUDE_SUFFIX):
                    skipped += 1
                    continue
                full = os.path.join(root, f)
                arc = os.path.relpath(full, WS)
                try:
                    z.write(full, arc)
                    added += 1
                except Exception:
                    skipped += 1
    return added, skipped


def pack_private(dst):
    """打包工作区外的关键文件"""
    items = [
        (os.path.join(HOME, ".termux", "hooks"), "hooks-installed"),
        (os.path.join(HOME, ".local", "bin"), "local-bin"),
        (os.path.join(HOME, ".123pan"), "123pan"),
        (os.path.join(HOME, ".mxy", "usage.log"), "usage.log"),
    ]
    added = 0
    with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for src, arc in items:
            if not os.path.exists(src):
                continue
            if os.path.isdir(src):
                for root, _, files in os.walk(src):
                    for f in files:
                        full = os.path.join(root, f)
                        rel = os.path.join(arc, os.path.relpath(full, src))
                        try:
                            z.write(full, rel)
                            added += 1
                        except Exception:
                            pass
            else:
                try:
                    z.write(src, arc)
                    added += 1
                except Exception:
                    pass
    return added


def main():
    if "--list" in sys.argv:
        if not os.path.isdir(OUT):
            print("还没有备份")
            return
        fs = sorted(f for f in os.listdir(OUT) if f.endswith(".zip"))
        if not fs:
            print("还没有备份")
            return
        print("已有备份：")
        for f in fs:
            p = os.path.join(OUT, f)
            print(f"  {f}  {human(os.path.getsize(p))}")
        return

    os.makedirs(OUT, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M")

    print("备份目录：" + OUT)
    print()

    p1 = os.path.join(OUT, f"工作区-{stamp}.zip")
    print("打包工作区…")
    n1, sk = pack_workspace(p1)
    print(f"  ✓ {os.path.basename(p1)}  {n1} 个文件  {human(os.path.getsize(p1))}"
          + (f"（跳过 {sk}）" if sk else ""))

    p2 = os.path.join(OUT, f"私有文件-{stamp}.zip")
    print("打包私有文件…")
    n2 = pack_private(p2)
    print(f"  ✓ {os.path.basename(p2)}  {n2} 个文件  {human(os.path.getsize(p2))}")

    print()
    print("换手机怎么用：")
    print("  1. 两个 zip 拷到新手机")
    print("  2. 解压工作区 zip 到 /sdcard/MXY/")
    print("  3. bash /sdcard/MXY/自动化/部署/接线.sh")
    print("  4. 私有文件解压：123pan → ~/，usage.log → ~/.mxy/")


if __name__ == "__main__":
    main()