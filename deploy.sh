#!/data/data/com.termux/files/usr/bin/bash
# ============================================================
# MXY 部署脚本（C 版）
#
# 只做一件事：建工作区 + 生成配置文件。程序由 build.sh 编译安装。
#
# 用法：
#     bash deploy.sh
#     bash deploy.sh --工作区 /路径
#     bash deploy.sh --update        （只提示，不动工作区）
# ============================================================

set -eu

RED=$'\033[31m'; GREEN=$'\033[32m'; YELLOW=$'\033[33m'; BLUE=$'\033[36m'; RESET=$'\033[0m'
say()  { echo "${BLUE}▸${RESET} $*"; }
ok()   { echo "${GREEN}✓${RESET} $*"; }
warn() { echo "${YELLOW}!${RESET} $*"; }
err()  { echo "${RED}✗${RESET} $*"; }
title() { echo; echo "${BLUE}━━━ $* ━━━${RESET}"; }

# ---------- 升级备份 / 回滚（9.1.20 批 5-3） ----------
# 每次安装前把「工作区配置」和「~/.mxy 状态文件」打包存一份，装坏了能退回去。
# 用法：bash deploy.sh --rollback [时间戳]   （不给时间戳就用最近一份）
备份根() { printf '%s\n' "$HOME/.mxy/升级备份"; }

打升级备份() {
    _root=$(备份根)
    if [ ! -d "$WORKSPACE/配置" ] && [ ! -d "$HOME/.mxy" ]; then return 0; fi
    mkdir -p "$_root" || return 0
    _ts=$(date +%Y%m%d-%H%M%S)
    _dir="$_root/$_ts"
    mkdir -p "$_dir" || return 0
    if [ -d "$WORKSPACE/配置" ]; then
        tar -czf "$_dir/配置.tar.gz" -C "$WORKSPACE" 配置 2>/dev/null || { rm -rf -- "$_dir"; return 0; }
    fi
    if [ -d "$HOME/.mxy" ]; then
        ( cd "$HOME/.mxy" && find . -maxdepth 1 -type f ! -name '*.log' -print0 \
            | tar --null -cf - -T - 2>/dev/null | gzip > "$_dir/home.tgz" ) || true
    fi
    printf '%s\n' "$_ts" > "$_root/最新" 2>/dev/null || true
    ls -1t "$_root" 2>/dev/null | grep -E '^[0-9]{8}-[0-9]{6}$' | tail -n +6 | while read -r _old; do
        rm -rf -- "$_root/$_old"
    done
    ok "升级前已备份：$_dir"
}

回滚() {
    _root=$(备份根)
    _want="${1:-}"
    if [ -z "$_want" ] || [ "$_want" = "latest" ]; then
        _want=$(cat "$_root/最新" 2>/dev/null || true)
    fi
    if [ -z "$_want" ] || [ ! -d "$_root/$_want" ]; then
        err "找不到升级备份：${_want:-（没有）}"
        ls -1 "$_root" 2>/dev/null | grep -E '^[0-9]{8}-[0-9]{6}$' | sed 's/^/    /'
        exit 1
    fi
    _dir="$_root/$_want"
    title "回滚到 $_want 之前"
    if [ -f "$_dir/配置.tar.gz" ]; then
        _keep="$WORKSPACE/配置-回滚前-$(date +%Y%m%d-%H%M%S)"
        if [ -d "$WORKSPACE/配置" ]; then mv -- "$WORKSPACE/配置" "$_keep" || true; fi
        tar -xzf "$_dir/配置.tar.gz" -C "$WORKSPACE" && ok "已恢复 配置/（回滚前那份另存在 $_keep）"
    else
        warn "这份备份里没有 配置.tar.gz，工作区配置没动"
    fi
    if [ -f "$_dir/home.tgz" ]; then
        tar -xzf "$_dir/home.tgz" -C "$HOME/.mxy" && ok "已恢复 ~/.mxy 的状态文件"
    fi
    # 程序本体优先找 PREFIX 里的（Termux 固定位置），找不到再走 PATH
    _bin="${PREFIX:-/data/data/com.termux/files/usr}/bin/mxy"
    if [ ! -f "$_bin" ]; then _bin=$(command -v mxy 2>/dev/null || true); fi
    if [ -n "$_bin" ] && [ -f "$_bin.bak" ]; then
        cp -p -- "$_bin" "$_bin.回滚前" 2>/dev/null || true
        mv -f -- "$_bin.bak" "$_bin"
        ok "程序本体换回上一版：$("$_bin" --版本 2>/dev/null || echo '？')"
    else
        warn "没找到 mxy.bak，程序本体没动（只有配置回去了）"
    fi
}


# 参数
MODE=install
WS_ARG=""
RB_TARGET=""
while [ $# -gt 0 ]; do
    case "$1" in
        --update)             MODE=update; shift ;;
        --rollback)
            MODE=rollback; shift
            if [ $# -gt 0 ] && [[ $1 != -* ]]; then RB_TARGET="$1"; shift; fi ;;
        --工作区|--workspace)
            if [ $# -lt 2 ] || [ -z "$2" ] || [[ $2 == --* ]]; then
                err "$1 需要工作区路径" >&2
                exit 2
            fi
            WS_ARG="$2"; shift 2 ;;
        -h|--help)
            echo "用法：bash deploy.sh [--工作区 /路径] [--update] [--rollback [时间戳]]"
            exit 0 ;;
        *) err "未知参数 $1" >&2; exit 2 ;;
    esac
done

if [ -n "$WS_ARG" ]; then WORKSPACE="$WS_ARG"; else WORKSPACE="/sdcard/MXY"; fi

PKG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

title "MXY 部署"

if [ "$MODE" = "update" ]; then
    say "--update 跳过工作区部署，仅更新程序"
    exit 0
fi

if [ "$MODE" = "rollback" ]; then
    回滚 "$RB_TARGET"
    exit 0
fi

# 装新版之前先备份（装坏了用 --rollback 退回去）
打升级备份

# ---------- 建工作区 ----------
title "工作区 $WORKSPACE"

mkdir -p "$WORKSPACE"/{01-源码,02-文档,03-临时,04-成品,05-交接,配置,skills,plugins,工具包,.会话} 2>/dev/null || {
    warn "写不了 $WORKSPACE，改到 \$HOME/MXY"
    WORKSPACE="$HOME/MXY"
    mkdir -p "$WORKSPACE"/{01-源码,02-文档,03-临时,04-成品,05-交接,配置,skills,plugins,工具包,.会话}
}
# 常用子目录预建：内核运行时按需会建，但提前建好省得第一次落盘才创建
mkdir -p "$WORKSPACE/03-临时/工具原文" "$WORKSPACE/03-临时/回复原文" \
         "$WORKSPACE/03-临时/参数原文" \
         "$WORKSPACE/05-交接/上下文" 2>/dev/null

WORKSPACE=$(cd -- "$WORKSPACE" && pwd -P)
ok "目录建好：$WORKSPACE"

# ---------- config.txt ----------
CFG="$WORKSPACE/配置/config.txt"

# 只把「仍然是旧默认值」的键后移；用户自己调过的一律不动。
迁移配置参数() {
    grep -qE '^[[:space:]]*(PROMPT_AT[[:space:]]*=[[:space:]]*0\.40|CLEAN_AT[[:space:]]*=[[:space:]]*0\.50|ARCHIVE_AT[[:space:]]*=[[:space:]]*0\.65|CLEAN_INTERVAL[[:space:]]*=[[:space:]]*8|MAX_TOOL_OUTPUT[[:space:]]*=[[:space:]]*30000|HANDOFF_EVERY[[:space:]]*=[[:space:]]*5)[[:space:]]*$' "$CFG" || return 0
    _mig="$CFG.migrate.$$"
    awk '
        /^[ \t]*PROMPT_AT[ \t]*=[ \t]*0\.40[ \t]*$/       { print "PROMPT_AT = 0.90"; next }
        /^[ \t]*CLEAN_AT[ \t]*=[ \t]*0\.50[ \t]*$/         { print "CLEAN_AT = 0.95"; next }
        /^[ \t]*ARCHIVE_AT[ \t]*=[ \t]*0\.65[ \t]*$/       { print "ARCHIVE_AT = 0.98"; next }
        /^[ \t]*CLEAN_INTERVAL[ \t]*=[ \t]*8[ \t]*$/        { print "CLEAN_INTERVAL = 100"; next }
        /^[ \t]*MAX_TOOL_OUTPUT[ \t]*=[ \t]*30000[ \t]*$/  { print "MAX_TOOL_OUTPUT = 15000"; next }
        /^[ \t]*HANDOFF_EVERY[ \t]*=[ \t]*5[ \t]*$/        { print "HANDOFF_EVERY = 0"; next }
        { print }
    ' "$CFG" > "$_mig"
    if [ -s "$_mig" ]; then
        chmod --reference="$CFG" "$_mig" && mv -f -- "$_mig" "$CFG" || return 1
        ok "压缩参数已按 8.2 默认值后移（缓存更稳）"
    fi
    rm -f "$_mig"
}

if [ -f "$CFG" ]; then
    # 留一份底：万一哪次被覆盖/改坏，能从 .bak 原样拿回来
    cp -f "$CFG" "$CFG.bak" || exit 1
    warn "config.txt 已存在，不覆盖（另存了 config.txt.bak）"
    迁移配置参数
else
    cat > "$CFG" << EOF
# ================================================================
#  MXY 配置  ·  版本 2.6
# ================================================================
#
#  这个文件分两块，从上往下：
#
#    ① 填写区：你要改的内容都在这里，一行一个
#    ② 说明区：每个键是什么意思、怎么调；全是注释，不用改
#
#  改完保存，下一条消息就生效，不用重启。
#  格式：键 = 值      # 后面是注释      不认识的键会被忽略
#
#  想用颜色看这个文件：在终端里敲
#      mxy --配置
#
# ================================================================
#  ① 填写区（只改这一块）
# ================================================================

# ①-1 必填：服务商给的密钥（形如 sk-xxxx）
# 填你自己的密钥，形如 sk-xxxx。
API_KEY = sk-你的密钥

# ①-2 接口地址：必须写完整，带到 /chat/completions
ENDPOINT = https://你的服务商地址/v1

# ①-3 模型名：按服务商文档写，大小写敏感
MODEL = 模型名

# ①-4 思考强度：low / medium / high（有的服务商认 xhigh）
REASONING = high

# ①-5 上下文窗口：单位 K，1K = 1024 token
#      128K = 131072 token      1M = 1024K
CONTEXT_K = 1024

# ------------------------------------------------------------------
#  ② 一般不用动（想调再看下面的说明区）
# ------------------------------------------------------------------

# 一条消息最多连续调几轮工具
MAX_TURNS = 50

# 默认在本地取第一条消息作为标题；on 会另发一次模型请求。
AUTO_TITLE = off

# 允许用 /img 把本地图片随消息发给支持视觉的模型（on/off）。
VISION = on

# 等待首字时收到插话就中断当前请求并重发（会多花一次输入费用）。on/off。

# 每几轮自动更新交接文档；0 = 关掉（默认关：每 N 轮会多调一次模型）
# 需要自动交接就改成 5；手动更新随时可用 /handoff
HANDOFF_EVERY = 0

# 交接文档注入上限（字节）。超了会被截断，只会保留前面部分。
# 8.4.27 及以前硬编码 6000，长一点就会把「重要约定」整段切掉且不提示。
HANDOFF_MAX_BYTES = 12000

# 三档压缩阈值（0.5 = 50%，必须从小到大）
# 8.2 起后移：清理会改写历史前缀，服务端缓存会整段作废，
# 所以宁可多留旧输出，也不要频繁清理。
PROMPT_AT = 0.90
CLEAN_AT = 0.95
ARCHIVE_AT = 0.98

# 清理冷却：距上次清理新增几条消息才允许再清。
# 太小 = 每轮都改写历史，缓存全废；太大 = 旧输出占地方。20 比较稳。
CLEAN_INTERVAL = 100

# 归档保留最近几轮原文 / 清理保留最近几条工具结果 / 每条留多少字节
KEEP_TURNS = 4
CLEAN_KEEP_TOOLS = 20
CLEAN_MAX_CHARS = 800

# 摘要最多多少字
SUMMARY_MAX_CHARS = 800

# 执行命令确认 / 写文件确认（默认 off = 全部放行，不再逐条问）
SHELL_CONFIRM = off
TOOL_CONFIRM = off

# 消息之间压不压横线（你 / AI 各一条，便于分辨）
# 内核保护：on = 模型不能改程序本体（bin/mxy、src/、deploy.sh 等），
# 改这些会被拦下并提示解锁；off = 完全不拦（不推荐）。
# 要让它自己迭代内核时：临时用 MXY_KERNEL_UNLOCK=1 跑那条命令即可。
KERNEL_LOCK = on

# 交互面板框线：label（带分区标签）/ box / round / double / rule
UI_STYLE = label

# 默认放行：on = 除内核本体外全部放开，不再弹任何确认。
# 手机上没 root，删不掉系统东西；有 root 后由外部权限 APK 兜底。
# off = 恢复逐条确认（人不在前台时会卡在确认框）。
AUTO_ALLOW = on

# 单次读文件上限 / 单次工具输出回给模型的上限（字节）
# 数据视图里会保留完整原文（单条最多 4MB），这个上限只影响喂给模型的部分
# 外部灌输入开关：on = 允许 ~/.mxy/inbox 把话塞给 AI
# 如果被脚本自动补发「继续」烦到，改成 off 就能一刀切断（内核直接无视）
INBOX = on

# 连接超时（秒）：走代理/VPN 时 10 秒常常不够，30 比较稳；0 = 交给系统
CONNECT_TIMEOUT = 30
# 流式请求总超时（秒）：上下文很大（150K+）时首字节可能等很久
REQUEST_TIMEOUT = 900

MAX_FILE_READ = 200000
MAX_TOOL_OUTPUT = 15000

# 每轮输入预算上限（token）。有效预算还受模型窗口和回复预留限制。
# 8.4.33 起放到 800K：别抢着整段重压，整段重压会改写历史前缀，服务端缓存全废。
CONTEXT_BUDGET = 800000

# 工具输出超过多少字符就落盘到 03-临时/工具原文/，
# 对话里只留头尾和路径；模型需要细节时自己「读文件」。
# 0 = 不落盘（仍按 MAX_TOOL_OUTPUT 截断）。
# 8.4.35 从 8000 降到 2000：实测一个长会话里工具输出占历史 46%，
# 其中 496 条是 ls/echo 这种几百字的，调小门槛才开始真正生效。
SPILL_CHARS = 2000

# 我的回复超过多少字符就落盘（0 = 不落盘）。
# 结论通常 1-2 千字，超过这个数基本是推导过程，留开头就够。
REPLY_SPILL_CHARS = 4000

# 工具调用参数（我写的命令 / Python 代码）超过多少字符就落盘到
# 03-临时/参数原文/，历史里只留压缩过的开头 + 路径。
# 为什么：这些代码执行完就没用了，实测能占历史体积三成以上，
# 但每轮请求都原样重发。0 = 不落盘。
ARGS_SPILL_CHARS = 2000

# 工作区目录（所有读写都限制在这里）
WORKSPACE = $WORKSPACE

# curl 路径：留空 = 自动找（部署包自带离线 curl，一般不用填）
# 不建议在这里接“自动重试”包装脚本：断流后自动重发，用户会以为程序自己在乱来。
# 断了就让内核报一句中文原因，用户自己重发即可。
CURL =

# ================================================================
#  ③ 说明区（全部是注释，只给你看，不用改）
# ================================================================

# ── 连接模型 ─────────────────────────────────────────────────────
#
# API_KEY
#   是什么  服务商发的密钥，等于钱包，别发给别人、别截图。
#   怎么填  整串复制到等号后面，不要加引号。
#   报错时  启动说「API_KEY 没填」就是这里空着。
#
# ENDPOINT
#   是什么  模型接口的完整地址（OpenAI 兼容格式）。
#   怎么填  必须带到 /chat/completions，例：
#             https://api.deepseek.com/v1/chat/completions
#             http://127.0.0.1:8080/v1/chat/completions   （本地模型）
#   换服务   通常只改这一行和 MODEL。
#
# MODEL
#   是什么  模型名。按服务商文档原样写，大小写敏感。
#   例子    deepseek-chat / deepseek-v4.1-flash / gpt-4o-mini
#
# REASONING
#   是什么  思考强度。low 快而省，medium 默认，high 想得深但慢。
#   说明    写 xhigh 也行；服务商不认的会直接忽略。

# ── 上下文 ───────────────────────────────────────────────────────
#
# CONTEXT_K
#   是什么  上下文窗口大小，单位 K；这里的 1K = 1024 个 token。
#   怎么填  照服务商文档写的窗口填。
#             128K  = 131072 token
#             1M    = 1024K
#   影响    填小了压缩来得早，白留空间；
#           填大了快到上限才压缩，可能被服务端截断。
#   底栏    显示「已用/有效输入预算」，窗口大小单独显示，不参与百分比。
#
# MAX_TURNS
#   是什么  一条消息里最多连续调用几轮工具。
#   怎么调  复杂任务 30–50；纯聊天 10 就够。越大越费 token。
#
# HANDOFF_EVERY
#   是什么  每几轮自动更新一次 05-交接/AGENTS.md。
#   说明    每次会多调一次模型；设 0 关掉，需要时手动 /handoff。
#
# HANDOFF_MAX_BYTES
#   是什么  交接文档注入进上下文的字节上限，默认 12000。
#   说明    超了只保留前面部分，末尾加一行「已截断」。
#           写短一点比调大更划算 —— 这份文档每轮都在花的钱里。
#           8.4.27 及以前固定 6000，够了但容易切掉硬规则，8.4.28 放宽到 12000。

# ── 压缩 ─────────────────────────────────────────────────────────
#
# 三档是递进的，程序会自动纠正顺序：
#
#   PROMPT_AT   只提示、不动数据：底栏出现「建议写交接」
#   CLEAN_AT    本地截短旧工具输出：不花钱、不调模型，秒完成
#   ARCHIVE_AT  把老对话压成摘要：要调一次模型，花钱、要等
#
#   窗口先为输出预留 1/8，最多预留 8192 token，再应用 CONTEXT_BUDGET 上限。
#   默认 128K 窗口的有效预算是 122880 token，三档为 67584 / 79872 / 98304。
#
#   想更省：0.40 / 0.50 / 0.65（压得更勤）
#   想多留原文：0.65 / 0.80 / 0.90（更贴近上限）
#
# KEEP_TURNS
#   归档时最近多少轮保留原文。太小会忘事，太大压不下多少；5–15 合适。
#
# CLEAN_KEEP_TOOLS
#   清理时最近多少条工具结果保持原样；更早的才截短。
#
# CLEAN_MAX_CHARS
#   清理时老工具结果每条留多少字节（按字符边界截，不会切坏中文）。
#
# ARGS_SPILL_CHARS
#   我写的命令/代码超过多少字符就落盘。这些执行完就没用，
#   但会一直跟着历史重发——这是长会话变贵的主要原因之一。
#
# SUMMARY_MAX_CHARS
#   归档摘要最多多少字。太小丢信息，太大没省多少。

# ── 安全 ─────────────────────────────────────────────────────────
#
# SHELL_CONFIRM
#   off = 默认，全部放行，执行命令不再问（连危险命令也不拦）
#   on  = 每条命令都问你；这时 危险命令.txt 里的会额外标红提醒
#
# TOOL_CONFIRM
#   off = 默认，写文件/改文件不确认
#   on  = 每次写文件都问

# ── 上限 ─────────────────────────────────────────────────────────
#
# MAX_FILE_READ    单次读文件最多多少字节，超出只读前面部分。
# MAX_TOOL_OUTPUT  单次工具输出最多回给模型多少字节，超出截断。

# ── 其它 ─────────────────────────────────────────────────────────
#
# WORKSPACE
#   工作区目录。文件工具只能碰这里面的东西；
#   会话、交接、压缩快照也都写在这下面。必须可写。
#
# CURL
#   留空就行：部署包自带离线 curl 和依赖库，
#   程序会查找 Termux 的 curl、PATH 和安装器提供的私有副本。
#   只有报 curl 错误时，才需要手动填，例如：/usr/bin/curl
#
# ── 改完怎么验证 ─────────────────────────────────────────────────
#
#    mxy --检查     打印当前配置、curl、工作区状态
#    mxy --配置     用颜色显示这个文件（键名黄色、值绿色、说明灰色）

EOF
    ok "已生成：配置/config.txt"
    warn "记得填 API_KEY"
fi

# ---------- 升级：取消旧的“断流自动重试”包装器 ----------
# 以前有人把 CURL 指到 mxy-retry-curl，断流后会自动重发一次，
# 用户看到的像程序自己在乱来。这里把这类配置清空，改回真正的 curl。
if [ -f "$CFG" ] && grep -qE '^[[:space:]]*CURL[[:space:]]*=[[:space:]]*.*(mxy-retry-curl|断流)' "$CFG"; then
    cp -f "$CFG" "$CFG.bak" 2>/dev/null || true
    sed -i 's#^[[:space:]]*CURL[[:space:]]*=.*$#CURL = #' "$CFG"
    ok "已取消自动重试（CURL 已清空，改用真正的 curl）"
fi

# ---------- 其余配置模板 ----------
for tmpl in 提示词.md 规则.md 工作区.txt 压缩.md 命令.txt 危险命令.txt 指令说明书.txt plan.md; do
    if [ -f "$WORKSPACE/配置/$tmpl" ]; then
        :
    elif [ -f "$PKG_DIR/templates/$tmpl" ]; then
        cp "$PKG_DIR/templates/$tmpl" "$WORKSPACE/配置/$tmpl"
        ok "已生成：配置/$tmpl"
    fi
done

# ---------- 升级：修复旧界面键并补上缺项 ----------
UI="$WORKSPACE/配置/界面.txt"
TPL="$PKG_DIR/templates/界面.txt"
if [ -f "$TPL" ]; then
    UI_SOURCE=/dev/null
    if [ -f "$UI" ]; then UI_SOURCE="$UI"; fi
    UI_TMP=$(mktemp "$UI.migrate.XXXXXXXX") || exit 1
    trap 'if [ -n "$UI_TMP" ]; then rm -f -- "$UI_TMP"; fi' EXIT
    if ! LC_ALL=C awk '
        function trim(s) {
            sub(/^[[:space:]]+/, "", s)
            sub(/[[:space:]]+$/, "", s)
            return s
        }
        function key(line) {
            if (line ~ /^[[:space:]]*#/ || !index(line, "=")) return ""
            return trim(substr(line, 1, index(line, "=") - 1))
        }
        FILENAME == ARGV[1] {
            k = key($0)
            if (!length(k) && $0 ~ /=/ && $0 !~ /^[[:space:]]*#/) {
                print "界面模板中有空键名" > "/dev/stderr"
                invalid = 1
                exit 1
            }
            if (!length(k)) next
            # 按 UTF-8 字节识别常用 CJK 汉字，不依赖 Termux 是否安装中文 locale。
            if (k !~ /^([A-Za-z0-9_]|\344[\270-\277][\200-\277]|[\345-\350][\200-\277][\200-\277]|\351[\200-\277][\200-\277])+$/) {
                print "界面模板中有非法键名：" k > "/dev/stderr"
                invalid = 1
                exit 1
            }
            template[++count] = $0
            next
        }
        {
            k = key($0)
            seen[k] = 1
            lines[++total] = $0
        }
        END {
            if (invalid) exit 1
            for (i = 1; i <= total; i++) {
                line = lines[i]
                k = key(line)
                if (k == "$新增思考色") {
                    if (seen["思考色"]) continue
                    sub(/[$]新增思考色/, "思考色", line)
                } else if (k == "横线色" && line ~ /=[[:space:]]*2[[:space:]]*(#|$)/) {
                    sub(/=[[:space:]]*2/, "= 90", line)
                }
                seen[key(line)] = 1
                print line
            }
            for (i = 1; i <= count; i++) {
                k = key(template[i])
                if (!seen[k]) {
                    print template[i]
                    seen[k] = 1
                }
            }
        }
    ' "$TPL" "$UI_SOURCE" > "$UI_TMP"; then
        err "界面.txt 迁移失败"
        exit 1
    fi
    if [ "$UI_SOURCE" = /dev/null ]; then
        cp "$TPL" "$UI_TMP" && mv -f "$UI_TMP" "$UI" || exit 1
        UI_TMP=""
        ok "已生成：配置/界面.txt"
    elif ! cmp -s "$UI" "$UI_TMP"; then
        if [ ! -e "$UI.pre-8.4.bak" ]; then
            cp -p "$UI" "$UI.pre-8.4.bak" || exit 1
        fi
        chmod --reference="$UI" "$UI_TMP" && mv -f "$UI_TMP" "$UI" || exit 1
        UI_TMP=""
        ok "界面.txt 已修复旧键并补齐缺项"
    fi
fi

# ---------- 升级：更新说明书（纯文档，先备份旧版） ----------
DOC="$WORKSPACE/配置/指令说明书.txt"
DOC_TPL="$PKG_DIR/templates/指令说明书.txt"
if [ -f "$DOC" ] && [ -f "$DOC_TPL" ] && ! grep -q '8.4 复检修复' "$DOC"; then
    if [ ! -e "$DOC.pre-8.4.bak" ]; then
        cp -p "$DOC" "$DOC.pre-8.4.bak" || exit 1
    fi
    cp "$DOC_TPL" "$DOC" || exit 1
    ok "指令说明书.txt 已更新到 8.4"
fi

# ---------- 部署接口文档（给 AI 按需读 / 给人看） ----------
# 给 AI 的放 skills/：内核每轮只注入索引（名字+一句话），
# 正文要 AI 自己去读，不占每轮 token。
if [ -f "$PKG_DIR/templates/内核接口-给AI.md" ] && [ ! -f "$WORKSPACE/skills/内核接口.md" ]; then
    cp "$PKG_DIR/templates/内核接口-给AI.md" "$WORKSPACE/skills/内核接口.md"
    ok "已生成：skills/内核接口.md（AI 按需读）"
fi
# 给人的放 02-文档/
if [ -f "$PKG_DIR/templates/内核接口-给人.md" ] && [ ! -f "$WORKSPACE/02-文档/内核接口说明书.md" ]; then
    cp "$PKG_DIR/templates/内核接口-给人.md" "$WORKSPACE/02-文档/内核接口说明书.md"
    ok "已生成：02-文档/内核接口说明书.md（给人看）"
fi

# ---------- 工作区种子（钩子/启动器/自动化脚本） ----------
# 8.4.33 起：deploy.sh 不只会建空目录，还会把整套自动化脚本铺进工作区，
# 装完就有通知、天气播报、用量记账、备份，不用再手动拷。
if [ -f "$PKG_DIR/pkg/seed.tar.gz" ]; then
    title "工作区种子"
    SEED_TMP="$PKG_DIR/.seed.$$"
    mkdir -p "$SEED_TMP"
    if tar xzf "$PKG_DIR/pkg/seed.tar.gz" -C "$SEED_TMP" 2>/dev/null; then
        _seeded=0
        _baked=0
        while IFS= read -r -d '' src; do
            rel=${src#"$SEED_TMP"/seed/}
            dst="$WORKSPACE/$rel"
            if [ -e "$dst" ]; then
                # 8.4.44：脚本/技能/文档/插件 = 框架资产，升级时要更新，
                # 覆盖前留 .bak；配置类（配置/）只补缺，绝不覆盖用户设置。
                case "$rel" in
                    配置/*)
                        continue ;;
                esac
                if cmp -s "$src" "$dst"; then
                    continue
                fi
                cp -p "$dst" "$dst.bak" 2>/dev/null
                cp -p "$src" "$dst"
                _baked=$((_baked + 1))
                continue
            fi
            mkdir -p "$(dirname "$dst")"
            cp -p "$src" "$dst"
            _seeded=$((_seeded + 1))
        done < <(find "$SEED_TMP/seed" -type f -print0 | sort -z)
        # 权限：脚本必须可执行
        find "$WORKSPACE/自动化" -type f \( -name '*.sh' -o -name '*.py' \) -exec chmod 0700 {} + 2>/dev/null || true
        find "$WORKSPACE/123云盘" -type f \( -name '*.sh' -o -name '*.py' \) -exec chmod 0700 {} + 2>/dev/null || true
        find "$WORKSPACE/阿里云OSS" -type f \( -name '*.sh' -o -name '*.py' \) -exec chmod 0700 {} + 2>/dev/null || true
        ok "已铺入 $_seeded 个新文件，更新 $_baked 个（旧版留 .bak，配置不覆盖）"
    else
        warn "seed 解包失败，跳过"
    fi
    rm -rf "$SEED_TMP"
fi

# ---------- python3（记账/天气播报要它） ----------
# 只在新机没有 python3 时安装，绝不动已经装好的环境。
if [ -f "$PKG_DIR/pkg/py-payload.tar.gz" ]; then
    title "python3"
    if command -v python3 >/dev/null 2>&1; then
        ok "已装：$(python3 -V 2>&1)"
    elif ! command -v dpkg >/dev/null 2>&1; then
        warn "没有 dpkg，装不了离线 python3；先 pkg install python"
    else
        PY_TMP="$PKG_DIR/.py.$$"
        mkdir -p "$PY_TMP"
        if tar xzf "$PKG_DIR/pkg/py-payload.tar.gz" -C "$PY_TMP" 2>/dev/null; then
            say "校验离线包 ..."
            if (cd "$PY_TMP/py-payload" && sha256sum --quiet -c SHA256SUMS 2>/dev/null); then
                ok "校验通过"
                say "安装 $(ls "$PY_TMP/py-payload"/*.deb | wc -l) 个包（约 10MB）..."
                # --skip-same-version：已装的同版本包跳过，不重装
                if dpkg -i --skip-same-version --force-depends "$PY_TMP/py-payload"/*.deb >/dev/null 2>&1; then
                    if python3 -c 'print("ok")' >/dev/null 2>&1; then
                        ok "python3 就绪：$(python3 -V 2>&1)"
                    else
                        warn "装完了但 python3 跑不起来，记账/天气会失效"
                    fi
                else
                    warn "dpkg 安装失败（可能有依赖冲突，不影响 mxy 本体）"
                fi
            else
                warn "离线包校验失败，拒绝安装"
            fi
        else
            warn "py-payload 解包失败"
        fi
        rm -rf "$PY_TMP"
    fi
fi

# ---------- termux-api（通知 / 定时任务） ----------
if [ -f "$PKG_DIR/pkg/api-payload.tar.gz" ]; then
    if ! command -v termux-notification >/dev/null 2>&1 && command -v dpkg >/dev/null 2>&1; then
        title "termux-api"
        API_TMP="$PKG_DIR/.api.$$"
        mkdir -p "$API_TMP"
        if tar xzf "$PKG_DIR/pkg/api-payload.tar.gz" -C "$API_TMP" 2>/dev/null \
           && (cd "$API_TMP/api-payload" && sha256sum --quiet -c SHA256SUMS 2>/dev/null); then
            if dpkg -i --skip-same-version --force-depends "$API_TMP/api-payload"/*.deb >/dev/null 2>&1; then
                ok "termux-api 命令就绪"
                warn "还要在手机上装 Termux:API 那个 App，否则通知发不出来"
            else
                warn "termux-api 安装失败，通知发不出来（不影响 mxy）"
            fi
        else
            warn "api-payload 校验或解包失败"
        fi
        rm -rf "$API_TMP"
    fi
fi

# ---------- 接线：把钩子/启动器装到系统位置 ----------
# 内核只认 ~/.termux/hooks/，系统定时只认 ~/.local/bin/ — 都在私有空间。
# 这一步失败不该拦住部署，降级成警告。
if [ -f "$WORKSPACE/自动化/部署/接线.sh" ]; then
    title "接线（钩子 / 启动器 / 定时任务）"
    WIRE_LOG=$(mktemp 2>/dev/null || echo "$HOME/.mxy-wire.log")
    if MXY_WORKSPACE="$WORKSPACE" bash "$WORKSPACE/自动化/部署/接线.sh" >"$WIRE_LOG" 2>&1; then
        _h=$(ls "$HOME/.termux/hooks"/*.sh 2>/dev/null | wc -l)
        ok "已装 $_h 个钩子"
        # 定时任务需要 Termux:API 的 App，注册不上就算了
        if command -v termux-job-scheduler >/dev/null 2>&1; then
            _j=$(termux-job-scheduler -p 2>/dev/null | grep -c Pending || true)
            [ "${_j:-0}" -gt 0 ] && ok "定时任务 ${_j} 个" || warn "定时任务没注册上（需要 Termux:API App）"
        fi
    else
        warn "接线没完全成功，看 $WIRE_LOG"
        tail -5 "$WIRE_LOG" 2>/dev/null | sed 's/^/    /'
    fi
fi

# ---------- 工具包 ----------
if [ -d "$PKG_DIR/templates/工具包" ]; then
    for kitdir in "$PKG_DIR/templates/工具包"/*/; do
        [ -d "$kitdir" ] || continue
        kitname=$(basename "$kitdir")
        if [ -d "$WORKSPACE/工具包/$kitname" ]; then
            :
        else
            cp -r "$kitdir" "$WORKSPACE/工具包/$kitname"
            ok "已放入工具包：$kitname"
        fi
    done
fi

# ---------- 通用 skills ----------
# 只放与本机无关的（路径、脚本名都不写死的那些）。
# 123云盘、通知收尾这类依赖本机路径和私有配置，不自动部署，
# 否则新机器上会生成一个跑不通的说明，反而误导 AI。
if [ -d "$PKG_DIR/templates/skills" ]; then
    mkdir -p "$WORKSPACE/skills"
    for sk in "$PKG_DIR/templates/skills"/*.md; do
        [ -f "$sk" ] || continue
        base=$(basename "$sk")
        if [ -f "$WORKSPACE/skills/$base" ]; then
            :
        else
            cp "$sk" "$WORKSPACE/skills/$base"
            ok "已生成：skills/$base"
        fi
    done
fi

# ---------- 交接文档 ----------
if [ ! -f "$WORKSPACE/05-交接/AGENTS.md" ]; then
    cat > "$WORKSPACE/05-交接/AGENTS.md" << EOF
# 全局交接

> 给下一个窗口的 AI 看的。每次开新对话会自动读进上下文。

## 当前在做什么

（还没开始）

## 最近完成

（暂无）

## 下一步

（暂无）

## 重要约定

- 工作区：$WORKSPACE
- 源码放 01-源码，文档放 02-文档，临时文件放 03-临时，成品放 04-成品
- 做完一件事，主动更新本文件
EOF
    ok "已生成交接文档"
fi

# 全部部署成功后才发布指针，让下次裸启动找到刚选择的工作区。
mkdir -p -- "$HOME/.mxy"
ptr_tmp=$(mktemp "$HOME/.mxy/.workspace.XXXXXXXX") || exit 1
if ! printf '%s\n' "$WORKSPACE" > "$ptr_tmp" || ! mv -fT -- "$ptr_tmp" "$HOME/.mxy/workspace"; then
    rm -f -- "$ptr_tmp"
    exit 1
fi

# ---------- 检查程序 ----------
title "检查程序"
if command -v mxy >/dev/null 2>&1; then
    ok "mxy 已安装：$(command -v mxy)"
elif [ -f "$PKG_DIR/mxy" ]; then
    ok "当前目录有 mxy，可以直接 ./mxy"
else
    warn "还没编译，先跑：bash build.sh"
fi

echo
echo "${GREEN}━━━ 部署完成 ━━━${RESET}"
echo
echo "  工作区：$WORKSPACE"
echo "  配置　：$WORKSPACE/配置/config.txt"
echo
echo "  下一步："
echo "    1. 填 API Key"
echo "         nano $WORKSPACE/配置/config.txt"
echo "    2. 编译（如果还没编译）"
echo "         bash build.sh"
echo "    3. 启动"
echo "         mxy"
echo
