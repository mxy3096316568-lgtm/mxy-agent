#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# 网页壳项目打包前语法检查
#
#   bash 自动化/taptap/检查.sh <目录> [目录2 ...]
#   bash 自动化/taptap/检查.sh 01-源码/公路之王开车养家/assets/www
#
# 递归找所有 .js 逐个做语法解析。全部通过退出码 0，有错退出码 1。
#
# 解析器优先级：
#   1) node --check（最准，装了 nodejs-lts 就用它）
#   2) python3 esprima（纯 python 兜底）
# esprima 对个别新版正则语法会误报 "Invalid regular expression"，
# 这类只当警告、不阻塞。
# ============================================================
set -u
[ $# -ge 1 ] || { sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }

if command -v node >/dev/null 2>&1; then
  MODE=node
else
  MODE=esprima
fi

python3 - "$@" <<PY
import sys, os, subprocess
MODE = "$MODE"
try:
    import esprima
    HAVE_ESPRIMA = True
except ImportError:
    HAVE_ESPRIMA = MODE == "esprima" and False
    HAVE_ESPRIMA = False

if MODE == "esprima" and not HAVE_ESPRIMA:
    print("✗ 缺解析器：装 node（pkg install nodejs-lts）或 python 包（pip install esprima）")
    sys.exit(2)

bad, warn, n = 0, 0, 0
for root_dir in sys.argv[1:]:
    for dirpath, _, files in os.walk(root_dir):
        for f in sorted(files):
            if not f.endswith('.js'):
                continue
            p = os.path.join(dirpath, f)
            n += 1
            if MODE == "node":
                r = subprocess.run(["node", "--check", p],
                                   capture_output=True, text=True)
                if r.returncode != 0:
                    msg = (r.stderr or "").strip().splitlines()
                    msg = msg[0] if msg else "语法错误"
                    print(f"✗ {p}\n  {msg}")
                    bad += 1
            else:
                try:
                    src = open(p, encoding='utf-8', errors='replace').read()
                except Exception as e:
                    print(f"✗ 读不了 {p}: {e}")
                    bad += 1
                    continue
                try:
                    esprima.parseScript(src)
                except Exception as e:
                    desc = getattr(e, 'description', None) or str(e)
                    line = getattr(e, 'lineNumber', None)
                    loc = f"{p}:{line}" if line else p
                    if "regular expression" in desc.lower():
                        print(f"⚠ {loc}  {desc}（esprima 误报，忽略）")
                        warn += 1
                    else:
                        print(f"✗ {loc}  {desc}")
                        bad += 1

if bad:
    print(f"\n✗ 语法检查失败：{bad} 个文件有问题（共 {n} 个 js，解析器 {MODE}）")
    sys.exit(1)
tail = f"，{warn} 个误报已忽略" if warn else ""
print(f"✓ 语法检查通过：{n} 个 js（解析器 {MODE}{tail}）")
PY
