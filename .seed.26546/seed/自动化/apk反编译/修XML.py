# -*- coding: utf-8 -*-
"""修 jadx 反编译出来的 res/*.xml 属性值（aapt2 报 attr/xx not found 时跑这个）

用法：
  python3 自动化/apk反编译/修XML.py <工程目录> [--试运行]

问题：jadx 把 latin:moreKeys="?,<" 原样写出来。aapt2 见到以 ? 开头的属性值
      就当成 ?attr/ 引用去查表，查不到就报：
        error: resource attr/,< (aka 包名:attr/,<) not found
修法：值前面补一个反斜杠，aapt2 就当普通字符串。合法的 ?attr/xxx 引用不动。

退出码：0 = 修完（可能 0 处）；1 = 参数错
"""
import os
import re
import sys

# 合法的资源引用：?attr/name、?android:attr/name、?com.x:attr/name
LEGAL_REF = re.compile(r"^\?[\w.]*:?[\w.]+/[\w.]+$")
# 带命名空间的属性（latin:moreKeys=...），排除 android: 和 xmlns:
ATTR = re.compile(r'((?!android:|xmlns:)[\w.]+:[\w]+)="([^"]*)"')


def 修一个文件(path, 试运行):
    s = open(path, encoding="utf-8").read()
    n = [0]

    def repl(m):
        val = m.group(2)
        if val.startswith("?") and not LEGAL_REF.match(val):
            n[0] += 1
            return '%s="\\%s"' % (m.group(1), val)
        return m.group(0)

    s2 = ATTR.sub(repl, s)
    if n[0] and not 试运行:
        open(path, "w", encoding="utf-8").write(s2)
    return n[0]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    试运行 = "--试运行" in sys.argv
    if not args:
        raise SystemExit("用法: 修XML.py <工程目录> [--试运行]")
    proj = args[0]
    res = os.path.join(proj, "res")
    if not os.path.isdir(res):
        raise SystemExit("找不到 %s，传工程目录（里面有 res/）" % res)

    total, files = 0, []
    for dp, _, fs in os.walk(res):
        for f in fs:
            if not f.endswith(".xml"):
                continue
            p = os.path.join(dp, f)
            k = 修一个文件(p, 试运行)
            if k:
                total += k
                files.append((os.path.relpath(p, proj), k))
    for rel, k in sorted(files):
        print("  %-52s %d 处" % (rel, k))
    print("共修 %d 处，涉及 %d 个文件%s" % (total, len(files), "（试运行，未落盘）" if 试运行 else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
