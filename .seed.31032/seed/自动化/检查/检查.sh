#!/data/data/com.termux/files/usr/bin/bash
# 用法：bash 自动化/检查/检查.sh
# 内核改完跑这一条：0 警告编译 → 全套测试 → 静态扫描。
# 失败的项会列出来；和 基线.txt 比只许降不许涨（警告、测试失败数、扫描计数）。
# 退出码 0 = 和基线持平或更好。
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC="${MXY_SRC:-$HOME/src834/mxy-src}"
BASE="$SCRIPT_DIR/基线.txt"
LOG="$SCRIPT_DIR/../../02-文档/质量审计/日志/检查失败.log"
OUT="${1:-}"

# 9.1.18：检查要在闸门关着的状态下跑，别带着解锁测
unset MXY_KERNEL_UNLOCK

get_base() { grep -E "^$1=" "$BASE" 2>/dev/null | head -1 | cut -d= -f2-; }
FAILED=0
LOGGED=0

# 9.1.18：失败时把最后 40 行输出留到日志，别吞掉
rm -f "$LOG"
log_fail() {
    mkdir -p "$(dirname "$LOG")"
    { echo "──── $1 ────"; printf '%s\n' "$2" | tail -40; echo; } >> "$LOG"
    LOGGED=1
}

echo "════ 1. 编译警告 ════"
# 9.1.18：gcc 在 Termux 上是指向 clang 的替身，两列是同一份结果，只留 clang + tcc
for cc in clang; do
    err=$(cd "$SRC" && $cc -Wall -Wextra -std=c11 -O2 -D_GNU_SOURCE -o /dev/null src/*.c -lm 2>&1)
    n=$(printf '%s\n' "$err" | grep -c 'warning:')
    b=$(get_base "${cc}警告")
    printf '%-6s 警告 %s 条（基线 %s）' "$cc" "$n" "$b"
    if [ -n "$b" ] && [ "$n" -gt "$b" ]; then echo "  ✗"; FAILED=1; log_fail "$cc 编译警告" "$err"; else echo ""; fi
done
# tcc 走 build.sh 那套手工宏
TCC_ARGS=(
    '-D__builtin_nanf(x)=0.0f'
    '-D__builtin_nan(x)=0.0'
    '-D__builtin_isnan(x)=((x)!=(x))'
    '-D__builtin_isinf(x)=0'
    '-D__builtin_object_size(p,t)=((unsigned long)-1)'
    '-D__builtin___memcpy_chk(d,s,n,z)=__builtin_memcpy(d,s,n)'
    '-D__builtin___strcpy_chk(d,s,z)=__builtin_strcpy(d,s)'
    '-D__builtin___snprintf_chk(s,n,f,l,e,...)=__builtin_snprintf(s,n,e,__VA_ARGS__)'
    '-DINT_MAX=2147483647'
    '-DINT_MIN=(-2147483647-1)'
)
err=$(cd "$SRC" && tcc "${TCC_ARGS[@]}" -o /dev/null src/*.c -lm 2>&1)
n=$(printf '%s\n' "$err" | grep -c 'warning:')
b=$(get_base "tcc警告")
printf '%-6s 警告 %s 条（基线 %s）' "tcc" "$n" "$b"
if [ -n "$b" ] && [ "$n" -gt "$b" ]; then echo "  ✗"; FAILED=1; log_fail "tcc 编译警告" "$err"; else echo ""; fi

echo
echo "════ 2. 测试 ════"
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
TMPOUT="$SCRIPT_DIR/.last-test.out"
for t in "${TESTS[@]}"; do
    name=$(echo "$t" | awk '{print $2}' | sed 's#test/##')
    if (cd "$SRC" && timeout 300 $t >"$TMPOUT" 2>&1); then
        echo "  ✓ $name"
    else
        echo "  ✗ $name"
        bad=$((bad + 1))
        log_fail "测试 $name" "$(cat "$TMPOUT")"
    fi
done
rm -f "$TMPOUT"
b=$(get_base "测试失败")
printf '失败 %s 项（基线 %s）\n' "$bad" "$b"
if [ -n "$b" ] && [ "$bad" -gt "$b" ]; then FAILED=1; fi

echo
echo "════ 3. 静态扫描 ════"
scan=$(python3 "$SCRIPT_DIR/扫描.py" "$SRC/src" 2>&1) || { FAILED=1; log_fail "静态扫描" "$scan"; }
printf '%s\n' "$scan"

echo
if [ "$FAILED" = 0 ]; then
    echo "全部通过（与基线持平或更好）"
else
    echo "有退步，看上面 ✗"
    [ -n "$LOGGED" ] && echo "失败输出已留到 $LOG（每项最后 40 行）"
fi
exit $FAILED
