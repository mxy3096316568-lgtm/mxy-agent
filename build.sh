#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# MXY 编译脚本
#
# 用法：
#     bash build.sh
#
# 安装包会自动带编译器；手动编译需要有 tcc / clang / gcc 之一。
# ============================================================

set -u

RED=$'\033[31m'; GREEN=$'\033[32m'; YELLOW=$'\033[33m'; BLUE=$'\033[36m'; RESET=$'\033[0m'
say()  { echo "${BLUE}▸${RESET} $*"; }
ok()   { echo "${GREEN}✓${RESET} $*"; }
warn() { echo "${YELLOW}!${RESET} $*"; }
err()  { echo "${RED}✗${RESET} $*"; }

cd "$(dirname "$0")" || exit 1

echo
echo "${BLUE}━━━ MXY 编译 ━━━${RESET}"

# 1. 检查编译器
say "检查编译器…"
BUILD_ONLY=0
case "${1:-}" in
    --build-only) BUILD_ONLY=1 ;;
    '') ;;
    *) err "未知参数 $1"; exit 2 ;;
esac
CC=""
# 9.1.31（F9）：改成 clang 优先、tcc 兜底。
# 原来 tcc 排第一，于是有 clang 的机器也走 tcc —— 而 tcc 分支认不了
# -fstack-protector-strong / -D_FORTIFY_SOURCE=2 / -fPIE -pie，安全加固是缺的。
# 想强制用 tcc 就显式 CC=tcc。
if command -v clang >/dev/null 2>&1; then
    CC=clang
elif command -v tcc >/dev/null 2>&1; then
    CC=tcc
elif command -v gcc >/dev/null 2>&1; then
    CC=gcc
elif command -v cc >/dev/null 2>&1; then
    CC=cc
fi

if [ -z "$CC" ]; then
    err "没有 C 编译器"
    echo
    echo "  如果用安装包，编译器会自动装好。"
    echo "  如果手动编译，需要先有 tcc / clang / gcc 之一。"
    exit 1
fi
ok "编译器：$CC"

# 2. 检查 curl（运行时要用）
say "检查 curl…"
if ! command -v curl >/dev/null 2>&1; then
    warn "没有 curl，程序发不了请求（编译可以继续，运行前需要它）"
else
    ok "curl：$(curl --version 2>&1 | head -1 | cut -d' ' -f1-2)"
fi

# 3. 编译和诊断日志先写到独立目录。
BUILD_DIR=$(mktemp -d .mxy-build.XXXXXXXX) || exit 1
BUILD_OUT="$BUILD_DIR/mxy"
BUILD_LOG="$BUILD_DIR/build.log"
INSTALL_TMP=""
cleanup_build() {
    rm -f -- "$BUILD_OUT" "$BUILD_LOG"
    rmdir -- "$BUILD_DIR"
    if [ -n "$INSTALL_TMP" ]; then rm -f -- "$INSTALL_TMP"; fi
}
trap cleanup_build EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
say "编译中…"
if [ "$CC" = "tcc" ]; then
    # 9.1.31（F9）：tcc 分支**仅作兜底**，没有 -fstack-protector-strong /
    # -D_FORTIFY_SOURCE=2 / -fPIE -pie，安全加固不完整。
    # 正式包请用 clang 分支（9.1.31 起 build.sh 已改成 clang 优先）。
    # 9.1.30 注：下面这些 -D __builtin_* 与 src/compat.h 里的同名兜底有重叠，
    # 是 tcc 能脱网编译的前提，故意不改（动它风险大于收益）。
    # tcc 体积只有 clang 的 1/40，编译也快。
    # 但 Termux 的 glibc 头文件按 clang 写的，有些宏 tcc 认不出来，
    # 这里手工补上：INT_MAX（limits.h）、__builtin_*（fortify 和 cJSON 用的）
    $CC \
      -D'__builtin_nanf(x)=0.0f' \
      -D'__builtin_nan(x)=0.0' \
      -D'__builtin_isnan(x)=((x)!=(x))' \
      -D'__builtin_isinf(x)=0' \
      -D'__builtin_object_size(p,t)=((unsigned long)-1)' \
      -D'__builtin___memcpy_chk(d,s,n,z)=__builtin_memcpy(d,s,n)' \
      -D'__builtin___strcpy_chk(d,s,z)=__builtin_strcpy(d,s)' \
      -D'__builtin___snprintf_chk(s,n,f,l,e,...)=__builtin_snprintf(s,n,e,__VA_ARGS__)' \
      -DINT_MAX=2147483647 \
      -DINT_MIN='(-2147483647-1)' \
      -o "$BUILD_OUT" src/*.c -lm >"$BUILD_LOG" 2>&1
    RC=$?
    grep -viE '^linker:|^WARNING: linker' "$BUILD_LOG" | head -30 || true
else
    # 9.1.30：加栈保护 / fortify / PIE（不加 -Werror：现有代码有警告就编不过）
    $CC -Wall -Wextra -std=c11 -O2 -D_GNU_SOURCE \
        -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE -pie \
        -o "$BUILD_OUT" src/*.c -lm >"$BUILD_LOG" 2>&1
    RC=$?
    head -30 "$BUILD_LOG" || true
fi

if [ "$RC" != "0" ] || [ ! -s "$BUILD_OUT" ]; then
    err "编译失败；旧版程序未被覆盖"
    exit 1
fi

if ! chmod +x "$BUILD_OUT" || ! mv -fT -- "$BUILD_OUT" mxy; then
    err "替换本地程序失败；旧版程序未被覆盖"
    exit 1
fi
SIZE=$(du -h mxy | cut -f1)
ok "编译成功：mxy ($SIZE)"

if [ "$BUILD_ONLY" = 1 ]; then exit 0; fi

# 4. 装到 PATH
PREFIX_DIR="${PREFIX:-/data/data/com.termux/files/usr}"
BIN_DIR="$PREFIX_DIR/bin"
if [ -w "$BIN_DIR" ] 2>/dev/null; then
    INSTALL_TMP=$(mktemp "$BIN_DIR/.mxy-install.XXXXXXXX") || exit 1
    if ! cp mxy "$INSTALL_TMP" || ! chmod 700 "$INSTALL_TMP" || ! mv -fT -- "$INSTALL_TMP" "$BIN_DIR/mxy"; then
        err "安装失败：$BIN_DIR/mxy"
        exit 1
    fi
    INSTALL_TMP=""
    ok "已安装到 $BIN_DIR/mxy"
    echo
    echo "  现在可以直接敲：${GREEN}mxy${RESET}"
else
    warn "装不到 $BIN_DIR，可以直接用：./mxy"
fi

echo
echo "${GREEN}━━━ 编译完成 ━━━${RESET}"
echo
echo "  下一步："
echo "    1. 部署配置（第一次）："
echo "         bash deploy.sh"
echo "    2. 填 API Key："
echo "         nano /sdcard/MXY/配置/config.txt"
echo "    3. 启动："
echo "         mxy"
echo
