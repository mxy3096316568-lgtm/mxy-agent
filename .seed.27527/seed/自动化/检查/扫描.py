#!/usr/bin/env python3
# 用法：python3 自动化/检查/扫描.py [源码目录]
# 数四类东西：strcpy( / sprintf( / strtok( / 固定栈缓冲 char x[N]
# 和 同目录的 基线.txt 比，涨了就算失败（退出码 1）
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = Path(sys.argv[1]) if len(sys.argv) > 1 else Path.home() / 'src834/mxy-src/src'

PATS = [
    ('strcpy(', r'\bstrcpy\s*\('),
    ('sprintf(', r'\bsprintf\s*\('),
    ('strtok(', r'\bstrtok\s*\('),
    ('char x[N]', r'\bchar\s+[\w\u4e00-\u9fff]+\s*\[\s*\d+\s*\]'),
]

# cJSON.c 是第三方（不重写）、compat.h 里是 tcc 的宏转发（不是调用），都不计
SKIP = {'cJSON.c', 'compat.h'}

now = {name: 0 for name, _ in PATS}
files = [f for f in sorted(SRC.glob('*.c')) + sorted(SRC.glob('*.h'))
         if f.name not in SKIP]
for f in files:
    text = f.read_text(encoding='utf-8', errors='replace')
    for name, pat in PATS:
        now[name] += len(re.findall(pat, text))

base_file = HERE / '基线.txt'
base = {}
if base_file.exists():
    for line in base_file.read_text(encoding='utf-8').splitlines():
        if '=' in line:
            k, v = line.split('=', 1)
            base[k.strip()] = v.strip()

bad = 0
for name, _ in PATS:
    old = base.get(name)
    mark = ''
    if old is None:
        mark = '（没基线）'
    elif now[name] > int(old):
        mark = f'  ✗ 涨了（基线 {old}）'
        bad = 1
    elif now[name] < int(old):
        mark = f'  ↓ 少了（基线 {old}）'
    print(f'{name:<12} {now[name]:>4}{mark}')
print(f'共 {len(files)} 个源文件')
sys.exit(bad)
