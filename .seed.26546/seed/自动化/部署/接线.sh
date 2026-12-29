#!/data/data/com.termux/files/usr/bin/bash
# 接线：把工作区里的脚本装到系统位置，让内核和系统能调用它们。
#
# 为什么需要这个脚本：
#   内核只认 ~/.termux/hooks/ 下的钩子，系统定时任务只认 ~/.local/bin/
#   下的启动器。这两个目录都在 Termux 私有空间，不在工作区里。
#   换手机、清数据之后它们就空了，得重新装。
#
# 工作区里存的是「源码母版」，本脚本负责复制过去。
# 可重复运行，跑多少次都不会坏。
#
# 用法：
#   bash /sdcard/MXY/自动化/部署/接线.sh          装/更新
#   bash /sdcard/MXY/自动化/部署/接线.sh --check  只检查，不动手
#   bash /sdcard/MXY/自动化/部署/接线.sh --undo   卸载（删钩子和任务）

set -u

# 工作区可覆盖：deploy.sh 会传 MXY_WORKSPACE，装到非默认位置时才对得上
WS="${MXY_WORKSPACE:-/sdcard/MXY}"
SRC="$WS/自动化"
HOOKS_SRC="$SRC/钩子"
BIN_SRC="$SRC/启动器"
BOOT_SRC="$SRC/开机"
HOOKS_DST="$HOME/.termux/hooks"
BIN_DST="$HOME/.local/bin"
BOOT_DST="$HOME/.termux/boot"
MANIFEST="$SRC/部署/清单.txt"

MODE="${1:-apply}"

ok()   { printf '  \033[32m✓\033[0m %s\n' "$*"; }
bad()  { printf '  \033[31m✗\033[0m %s\n' "$*"; }
info() { printf '  \033[36m·\033[0m %s\n' "$*"; }

# ── 读清单 ────────────────────────────────────
# sed -e '$a\' 会给最后一行补上换行，否则 read 读不到最后一行
manifest_lines() { sed -e '$a\' "$MANIFEST"; }

# ── 依赖检查 ──────────────────────────────────
check_deps() {
    echo "依赖检查"
    local miss=0
    for c in bash python3 curl; do
        if command -v "$c" >/dev/null 2>&1; then
            ok "$c"
        else
            bad "$c 缺失"
            miss=1
        fi
    done
    # termux-api 提供通知、震动、定时任务
    for c in termux-notification termux-job-scheduler; do
        if command -v "$c" >/dev/null 2>&1; then
            ok "$c"
        else
            bad "$c 缺失（pkg install termux-api）"
            miss=1
        fi
    done
    return $miss
}

# ── 前置检查 ──────────────────────────────────
preflight() {
    echo "前置检查"
    if [ ! -d "$WS" ]; then
        bad "工作区不存在：$WS"
        exit 1
    fi
    ok "工作区 $WS"

    if [ ! -f "$MANIFEST" ]; then
        bad "清单不存在：$MANIFEST"
        exit 1
    fi
    ok "清单 $MANIFEST"

    if [ ! -d "$HOOKS_SRC" ]; then
        bad "钩子源码目录不存在：$HOOKS_SRC"
        exit 1
    fi
    ok "钩子源码 $HOOKS_SRC"
}

# ── 安装钩子 ──────────────────────────────────
install_hooks() {
    echo
    echo "安装钩子 → $HOOKS_DST"
    mkdir -p "$HOOKS_DST" || { bad "建目录失败"; return 1; }

    local n=0
    while read -r kind name rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        [ "$kind" = "钩子" ] || continue

        local s="$HOOKS_SRC/$name"
        local d="$HOOKS_DST/$name"
        if [ ! -f "$s" ]; then
            bad "$name（源码缺失）"
            continue
        fi
        if cp "$s" "$d" && chmod 700 "$d"; then
            ok "$name"
            n=$((n+1))
        else
            bad "$name（复制失败）"
        fi
    done < <(manifest_lines)
    info "共 $n 个"
}

# ── 安装启动器 ────────────────────────────────
install_launchers() {
    echo
    echo "安装启动器 → $BIN_DST"
    mkdir -p "$BIN_DST" || { bad "建目录失败"; return 1; }

    local n=0
    while read -r kind name rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        [ "$kind" = "启动器" ] || continue

        local s="$BIN_SRC/$name"
        local d="$BIN_DST/$name"
        if [ ! -f "$s" ]; then
            bad "$name（源码缺失）"
            continue
        fi
        if cp "$s" "$d" && chmod 700 "$d"; then
            ok "$name"
            n=$((n+1))
        else
            bad "$name（复制失败）"
        fi
    done < <(manifest_lines)
    info "共 $n 个"
}

# ── 安装开机脚本 ──────────────────────────────
install_boot() {
    echo
    echo "安装开机脚本 → $BOOT_DST"
    mkdir -p "$BOOT_DST" || { bad "建目录失败"; return 1; }

    local n=0
    while read -r kind name rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        [ "$kind" = "开机" ] || continue

        local s="$BOOT_SRC/$name"
        local d="$BOOT_DST/$name"
        if [ ! -f "$s" ]; then
            bad "$name（源码缺失）"
            continue
        fi
        if cp "$s" "$d" && chmod 700 "$d"; then
            ok "$name"
            n=$((n+1))
        else
            bad "$name（复制失败）"
        fi
    done < <(manifest_lines)
    info "共 $n 个"
    if [ "$n" -gt 0 ]; then
        if [ ! -d "$HOME/.termux/boot" ] || ! pm list packages 2>/dev/null | grep -q "com.termux.boot"; then
            info "提示：开机脚本需要装 Termux:Boot 应用才会执行（不装也不影响定时任务）"
        fi
    fi
}

# ── 注册定时任务 ──────────────────────────────
install_jobs() {
    echo
    echo "注册定时任务"
    local n=0
    while read -r kind id name mins rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        [ "$kind" = "任务" ] || continue

        local script="$BIN_DST/$name"
        if [ ! -f "$script" ]; then
            bad "任务 $id（启动器缺失：$name）"
            continue
        fi
        # 安卓最小周期 15 分钟，小于就按 15 算
        local ms=$(( mins * 60000 ))
        [ "$ms" -lt 900000 ] && ms=900000

        # persisted=重启后保留；battery-not-low=false 省电模式也跑
        if termux-job-scheduler -s "$script" --job-id "$id" --period-ms "$ms" \
               --persisted true --battery-not-low false >/dev/null 2>&1; then
            ok "job $id → $name（每 $((ms/60000)) 分钟）"
            n=$((n+1))
        else
            bad "job $id 注册失败"
        fi
    done < <(manifest_lines)
    info "共 $n 个"
}

# ── 卸载 ──────────────────────────────────────
do_undo() {
    echo "卸载"
    while read -r kind name rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        case "$kind" in
            钩子)
                if [ -f "$HOOKS_DST/$name" ]; then
                    rm -f "$HOOKS_DST/$name" && ok "删钩子 $name"
                fi ;;
            启动器)
                if [ -f "$BIN_DST/$name" ]; then
                    rm -f "$BIN_DST/$name" && ok "删启动器 $name"
                fi ;;
            开机)
                if [ -f "$BOOT_DST/$name" ]; then
                    rm -f "$BOOT_DST/$name" && ok "删开机脚本 $name"
                fi ;;
        esac
    done < <(manifest_lines)

    while read -r kind id name mins rest; do
        case "$kind" in ''|'#'*) continue ;; esac
        [ "$kind" = "任务" ] || continue
        termux-job-scheduler --cancel --job-id "$id" >/dev/null 2>&1 && ok "取消 job $id"
    done < <(manifest_lines)

    echo
    info "工作区里的源码没动，随时可以重新装"
}

# ── 主流程 ────────────────────────────────────
preflight
echo

case "$MODE" in
    --check)
        check_deps
        echo
        echo "工作区里的源码："
        ls -1 "$HOOKS_SRC" 2>/dev/null | sed 's/^/  钩子  /'
        ls -1 "$BIN_SRC" 2>/dev/null | sed 's/^/  启动器 /'
        ls -1 "$BOOT_SRC" 2>/dev/null | sed 's/^/  开机  /'
        echo
        echo "已装到系统："
        ls -1 "$HOOKS_DST" 2>/dev/null | sed 's/^/  hooks\//' || echo "  hooks/ （空）"
        ls -1 "$BOOT_DST" 2>/dev/null | sed 's/^/  boot\//' || echo "  boot/ （空）"
        echo
        echo "定时任务："
        termux-job-scheduler -p 2>&1 | grep Pending | sed 's/^/  /' || echo "  （无）"
        ;;
    --undo)
        do_undo
        ;;
    *)
        check_deps
        echo
        install_hooks
        install_launchers
        install_boot
        install_jobs
        echo
        echo "完成。定时任务列表："
        termux-job-scheduler -p 2>&1 | grep Pending | sed 's/^/  /' || echo "  （无）"
        ;;
esac