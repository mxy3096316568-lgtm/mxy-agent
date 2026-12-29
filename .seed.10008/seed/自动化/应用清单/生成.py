#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成手机应用清单（包名 / 应用名 / 启动 Activity）

用法：
  python3 自动化/应用清单/生成.py          # 重新扫描全部，写 清单.md + 清单.tsv
  python3 自动化/应用清单/生成.py 微信      # 按名字或包名模糊查（不重扫）

要点：
  * aapt2 badging 的 launchable-activity 会挑错（可能挑到 leakcanary 调试页），
    这里自己解 AndroidManifest，取「MAIN+LAUNCHER 且没有 enabled=false」的那个。
  * 打开应用用显式：am start -n 包名/Activity。
    `am start -a MAIN -c LAUNCHER -p 包名` 在这台机器上解析不出来，别用。
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
AAPT = os.path.expanduser("~/dk/tools/aapt2")


def sh(cmd, timeout=180):
    """Termux 里直接跑 shell 命令"""
    p = subprocess.run(cmd, shell=isinstance(cmd, str), capture_output=True,
                       text=True, timeout=timeout)
    return (p.stdout or "") + (p.stderr or "")


def list_pkgs():
    out = sh(["pm", "list", "packages", "-3", "-f"])
    r = {}
    for line in out.splitlines():
        line = line.strip()
        i = line.find("package:")
        body = line[i + 8:] if i >= 0 else ""
        if "=" not in body:
            continue
        path, pkg = body.rsplit("=", 1)
        pkg, path = pkg.strip(), path.strip()
        if pkg and path.endswith(".apk") and pkg not in r:
            r[pkg] = path
    return r


def label_of(path):
    try:
        bg = subprocess.run([AAPT, "dump", "badging", path],
                            capture_output=True, text=True, timeout=60).stdout
    except Exception:
        return None
    for line in bg.splitlines():
        if line.startswith("application-label:"):
            return line.split(":", 1)[1].strip().strip("'")
    return None


def launcher_of(path):
    """从 AndroidManifest 找 MAIN+LAUNCHER 且 enabled != false 的组件"""
    try:
        out = subprocess.run([AAPT, "dump", "xmltree", path, "--file", "AndroidManifest.xml"],
                             capture_output=True, text=True, timeout=90).stdout
    except Exception:
        return None
    lines = out.splitlines()
    names = []
    for i, line in enumerate(lines):
        s = line.strip()
        if not (s.startswith("E: activity ") or s.startswith("E: activity-alias")):
            continue
        tag = s[3:].split(" ")[0]
        d = len(line) - len(line.lstrip())
        blk = []
        for l2 in lines[i + 1:]:
            s2 = l2.strip()
            if s2.startswith("E: ") and (len(l2) - len(l2.lstrip())) <= d:
                break
            blk.append(s2)
        txt = "\n".join(blk)
        if "category.LAUNCHER" not in txt or "action.MAIN" not in txt:
            continue
        en = re.search(r"android:enabled\(0x[0-9a-f]+\)=(\S+)", txt)
        if en and en.group(1) == "false":
            continue
        nm = re.search(r'android:name\(0x[0-9a-f]+\)="([^"]+)"', txt)
        if not nm:
            continue
        # alias 优先（它就是桌面图标点的那个），但两者都能开
        if tag == "activity-alias":
            names.insert(0, nm.group(1))
        else:
            names.append(nm.group(1))
    return names[0] if names else None


def scan():
    pkgs = list_pkgs()
    rows = []
    for pkg in sorted(pkgs):
        path = pkgs[pkg]
        label = label_of(path) or pkg
        act = launcher_of(path) or ""
        rows.append((pkg, label, act))
    rows.sort(key=lambda x: (x[1].lower(), x[0]))
    with open(os.path.join(HERE, "清单.tsv"), "w", encoding="utf-8") as f:
        for pkg, label, act in rows:
            f.write("%s\t%s\t%s\n" % (pkg, label, act))
    with open(os.path.join(HERE, "清单.md"), "w", encoding="utf-8") as f:
        f.write("# 已安装应用清单\n\n")
        f.write("共 %d 个。打开方式：`am start -n 包名/Activity`\n\n" % len(rows))
        f.write("| 应用名 | 包名 | Activity |\n|---|---|---|\n")
        for pkg, label, act in rows:
            f.write("| %s | `%s` | `%s` |\n" % (label, pkg, act or "-"))
    print("扫到 %d 个，写入 清单.md / 清单.tsv" % len(rows))


def query(kw):
    tsv = os.path.join(HERE, "清单.tsv")
    if not os.path.exists(tsv):
        print("还没有清单，先不带参数跑一次")
        return 1
    hit = 0
    for line in open(tsv, encoding="utf-8"):
        f = line.rstrip("\n").split("\t")
        if len(f) < 2:
            continue
        if kw.lower() in f[0].lower() or kw in f[1]:
            print("%s\t%s\t%s" % (f[1], f[0], f[2] if len(f) > 2 else ""))
            hit += 1
    if not hit:
        print("没找到 %s" % kw)
    return 0


if __name__ == "__main__":
    if len(sys.argv) > 1:
        sys.exit(query(sys.argv[1]))
    scan()
