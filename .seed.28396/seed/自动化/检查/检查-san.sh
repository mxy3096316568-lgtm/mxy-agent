#!/data/data/com.termux/files/usr/bin/bash
# 用法：bash 自动化/检查/检查-san.sh
# sanitizer 门：用 CC=~/cc-asan（clang -fsanitize=address,undefined）跑全部测试入口。
# 和 基线.txt 的 sanitizer失败 比，涨了算失败（退出码 1）。
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC="${MXY_SRC:-$HOME/src834/mxy-src}"
BASE="$SCRIPT_DIR/基线.txt"
SAN="${MXY_SAN_CC:-$HOME/cc-asan}"
unset MXY_KERNEL_UNLOCK

get_base() { grep -E "^$1=" "$BASE" 2>/dev/null | head -1 | cut -d= -f2-; }
FAILED=0

if [ ! -x "$SAN" ]; then
    echo "找不到 $SAN（sanitizer 编译器），跳过" >&2
    exit 1
fi
if [ ! -d "$SRC" ]; then
    echo "找不到源码树 $SRC" >&2
    exit 1
fi

echo "════ sanitizer 测试（CC=$SAN） ════"
TESTS=(
    "bash test/run_tests.sh"
    "bash test/test_persistence.sh"
    "python3 test/test_backups.py"
    "python3 test/test_config_skills.py"
    "python3 test/test_interrupt.py"
    "python3 test/test_mcp_kits.py"
    "python3 test/test_metrics.py ./mxy"
    "python3 test/test_stream_tools.py"
    "python3 test/test_ui.py"
    "python3 test/test_vision.py"
)
bad=0
for t in "${TESTS[@]}"; do
    name=$(echo "$t" | awk '{print $2}' | sed 's#test/##')
    if (cd "$SRC" && CC="$SAN" timeout 300 $t >/dev/null 2>&1); then
        echo "  ✓ $name"
    else
        echo "  ✗ $name"
        bad=$((bad + 1))
    fi
done
b=$(get_base "sanitizer失败")
printf '失败 %s 项（基线 %s）\n' "$bad" "$b"
if [ -n "$b" ] && [ "$bad" -gt "$b" ]; then FAILED=1; fi

if [ "$FAILED" = 0 ]; then echo "sanitizer 全过（与基线持平或更好）"; else echo "sanitizer 有退步"; fi
exit $FAILED
