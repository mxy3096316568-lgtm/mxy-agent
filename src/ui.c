/*
 * ui.c —— 完整 TUI
 *
 * 布局（顺序固定）：
 *
 *   ┌────────────────────────────┐
 *   │ 对话区（占满，可滚动）        │
 *   ├────────────────────────────┤
 *   │ 📁 当前工程                 │  1 行
 *   ├────────────────────────────┤
 *   │ 思考区（只在思考时出现）      │  最多 N 行
 *   ├────────────────────────────┤
 *   │ ● 状态  第 N 轮  [ESC]      │  1 行
 *   ├────────────────────────────┤
 *   │ > 输入框                    │  1 行
 *   ├────────────────────────────┤
 *   │ 上下文 / 缓存 / 速度         │  2 行
 *   └────────────────────────────┘
 *
 * 响应式：宽 < 46 指标栏压缩；高 < 20 思考区最多 3 行。
 * 本文件主要函数：
 *   ui_init     初始化界面
 *   ui_run      主事件循环
 *   提交输入    回车后把一行交出去
 *   ui_cleanup  退出时还原终端
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ui.h"
#include "commands.h"
#include "compress.h"
#include "kits.h"
#include "memory.h"
#include "term.h"
#include "tools.h"
#include "util.h"
#include "version.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <time.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

#define COL_DEFAULT 0
#define COL_USER    1
#define COL_AI      2
#define COL_DIM     5
#define COL_TOOL    3
#define COL_SYS     4
#define COL_THINK   6

#define LOG_BYTES (256 * 1024)
#define LOG_ROWS 4096

#define 会话上限 32      /* 会话列表最多能装几条（配置里的「会话条数」不能超过它） */

typedef struct {
    size_t start, length;
} LogRow;

typedef struct {
    char *text;
    int   color;
} Line;

typedef enum {
    思考滚动正文,
    思考状态行,
    思考关闭,
} 思考模式;

/* 颜色主题：全部来自 配置/界面.txt，AI 和用户都能直接改 */
typedef struct {
    /* 颜色（已含 ESC[ ... m，空字符串表示不换色） */
    char 用户[64];
    char AI[64];
    char 工具[64];
    char 系统[64];
    char 思考[64];
    char 横线[64];
    char 状态栏[80];
    char 指标栏[80];
    char 强调[64];
    char 输入[64];
    char 重置[16];

    /* 分隔线 */
    int  分隔线开关;
    char 用户分隔[64];
    char AI分隔[64];
    char 分隔线字符[8];
    char 分隔线宽度[16];      /* full 或数字 */

    /* 输入框 */
    char 输入前缀[16];        /* 默认 "> " */
    char 输入提示[64];        /* 空输入时的占位提示 */
    char 插话提示[16];        /* 忙碌时 "插话> " */

    /* 状态栏 */
    char 就绪文案[32];
    char 中断文案[32];
    int  状态栏开关;
    int  指标栏开关;

    /* 思考区 */
    思考模式 思考显示;
    char 思考中[48];
    char 思考完成[64];

    /* 指标栏 */
    char 指标显示[128];       /* 逗号分隔：上下文,缓存,速度,模型 */

    /* 面板标签 */
    char 标签输入[16];
    char 标签状态[16];
    char 标签指标[16];

    /* 8.3：更细的界面项 */
    char 状态栏格式[256];     /* {工程} {状态} {轮} {中断} {退出} */
    char 数字单位[8];         /* auto / K / M */
    char 命令排队文案[160];   /* 含 {命令} 占位符 */
    char 面板左上[8], 面板右上[8], 面板左下[8], 面板右下[8];
    char 面板横线[8], 面板竖线[8], 面板左中[8], 面板右中[8];
    int  左边距, 右边距;      /* 对话区左右缩进，默认 0 */
    int  消息间隔行;          /* 每条消息前空一行，默认 0 */
    int  续行缩进模式;        /* 0=顶格 1=跟前缀同宽 2=固定列数 */
    int  续行缩进列;
    int  剥markdown;          /* 屏幕上剥掉 ** 和行首 #，默认 1 */
    char 窄屏收缩顺序[64];    /* 指标,标签,面板 */
    int  输入竖线;            /* 输入行左右竖线 */
    int  输入上边框;          /* 输入行上边框 */
    int  输入下边框;          /* 输入行下边框（状态栏前的分隔线） */

    /* 9.1.6 等回复时的提示：阈值(秒) + 文案，按秒数从小到大 */
    int  等阈值[4];
    char 等提示[4][96];
    int  会话条数;            /* 历史会话列表最多显示几条 */
} Theme;

typedef struct {
    Config  *cfg;
    Session *sess;

    Theme theme;

    int rows, cols;

    int chat_top, chat_h;
    int think_top, think_h;
    int status_row, status_h;
    int input_row;
    int metric_top, metric_h;

    /* 交互面板（输入/状态/指标）的框线 */
    int  panel_top, panel_bottom, panel_sep1, panel_sep2;
    int  有面板;      /* 0 = 终端太矮，退回无边框 */
    int  有竖线;      /* rule 样式没有竖线 */
    int  有标签;      /* label 样式在分隔线上写区域名 */
    char 框v[8], 框h[8], 框tl[8], 框tr[8], 框bl[8], 框br[8], 框ml[8], 框mr[8];

    Line *lines;
    int   line_count, line_cap;
    int   scroll;

    StrBuf 思考显示;          /* 主视图里正在滚动的思考（回复一到就清掉） */
    int    思考块行数;        /* 主视图里已画的思考行数 */
    int    思考起始行;        /* 思考块起始行；-1 = 当前没有画在正文里 */
    int    thinking_on;

    /* 数据视图：完整思考/工具/结果，Tab 切换 */
    StrBuf 日志;
    LogRow 日志行[LOG_ROWS]; /* 指向有界原文的环形行索引 */
    int    日志行首, 日志行数, 日志折宽, 日志尾宽;
    size_t 日志已分行;
    int    日志新行, 日志转义, 日志已裁;
    int    看日志;
    int    日志滚动;
    const char *确认名称, *确认详情;
    size_t 确认偏移, 确认下一页;
    int 确认可允许;
    const char *队列提示;

    /* 流式正文：边收边显示，结束后转成普通行 */
    StrBuf live;
    int    live_on;
    int    live_start;

    char input[8192];
    char 上一消息作者[16];
    double 补画至;            /* >0 时到点再整屏重画一次（应对恢复瞬间的假尺寸） */       /* 分隔线用：上一条消息是谁说的 */
    int  input_len;
    int  input_pos;           /* 光标字节偏移，永远停在字符边界 */

    /* ↑ 调历史输入 */
    char 输入历史[20][512];
    int  历史数;
    int  历史位;              /* -1 = 不在翻历史 */

    char state[48];
    int  退出;

    /* 工具执行计时（给状态行用） */
    int    tool_running;
    double tool_start;
    int    tool_sec;

    /* 排队中的插话：思考/执行时打的字，轮到下一轮时插进对话 */
    char *排队[8];
    int   排队数;
    double 上次插话时间;   /* 连续语音/输入法分段的合并窗口 */
    int    指标项已核对;     /* 启动后只提示一次配置里的未知指标名 */

    /* 忙碌时输入的斜杠命令：本轮结束后由界面执行，绝不发给模型 */
    char 命令排队[4][512];
    int  命令排队数;

    int    busy;          /* 正在等模型/跑工具：输入框改成“插话>” */
    char   上次inbox[4096];   /* 上一条 inbox 内容，用来去重 */
    double 待发至;        /* >0：已按回车，等到点再发（给语音/输入法留合并时间） */
    double 上次回车;      /* 上一次回车时间：连按两次 = 立刻发送 */
    double 请求开始;      /* 本轮请求开始时间，给状态行计时 */
    int    首字已到;      /* 是否已经收到第一个字 */

    /* 会话选择器 */
    int  选会话;
    int  会话选中;
    int  会话条数;
    char 会话sid[会话上限][80];
    char 会话题[会话上限][160];
    char 会话时[会话上限][32];
    int    状态帧;        /* 状态行的小动画 */
    unsigned long long 上次正文哈希;  /* 防同一条回复被渲染两次 */
    double 上次正文时间;
    char   上次正文作者[8];
} TUI;

static void 冲刷插话(TUI *t);
static void 追加输入(TUI *t, const char *s, size_t n);
static void 重绘输入(TUI *t);

/* ============================================================
 * 9.1.5 输入拼字：凑齐一个合法 UTF-8 字符才交出去
 * 旧版靠 100ms 超时猜一个汉字收没收完，跑久了超时就把首字节单独
 * 交出去 → 输入框里一堆 ?。现在按字节计数攒，非法序列直接丢。
 * ============================================================ */
static unsigned char g_拼字[4];
static int g_拼字需 = 0;   /* 这个字符一共几个字节 */
static int g_拼字有 = 0;   /* 已经攒了几个 */

static void 拼字复位(void) { g_拼字需 = 0; g_拼字有 = 0; }

/* 喂一个字节；凑齐一个合法字符就写进 out（返回字节数），否则返回 0 */
static int 拼utf8(unsigned char c, char *out) {
    if (g_拼字需 == 0) {
        if (c < 0x80) { out[0] = (char)c; out[1] = '\0'; return 1; }
        int n = utf8_char_len(c);
        /* 过长编码 / 代理 / 超范围的首字节，直接丢 */
        if (n < 2 || n > 4 || c < 0xC2 || c > 0xF4) return 0;
        g_拼字[0] = c;
        g_拼字需 = n;
        g_拼字有 = 1;
        return 0;
    }
    if ((c & 0xC0) != 0x80) {
        /* 半截字符后面跟了个新首字节：丢掉半截，这个字节按新字符重来 */
        拼字复位();
        return 拼utf8(c, out);
    }
    g_拼字[g_拼字有++] = c;
    if (g_拼字有 < g_拼字需) return 0;
    int n = g_拼字需;
    unsigned char b = g_拼字[0];
    int ok = 1;
    if (b == 0xE0 && g_拼字[1] < 0xA0) ok = 0;
    if (b == 0xED && g_拼字[1] >= 0xA0) ok = 0;
    if (b == 0xF0 && g_拼字[1] < 0x90) ok = 0;
    if (b == 0xF4 && g_拼字[1] >= 0x90) ok = 0;
    if (ok) { memcpy(out, g_拼字, (size_t)n); out[n] = '\0'; }
    拼字复位();
    return ok ? n : 0;
}

/* 9.1.5 兜底闸：只留合法 UTF-8，非法字节丢掉（既不显示也不发出去） */
static size_t 只留合法utf8(const char *s, size_t n, char *dst) {
    size_t i = 0, k = 0;
    while (i < n) {
        unsigned char b = (unsigned char)s[i];
        if (b < 0x80) { dst[k++] = (char)b; i++; continue; }
        int m = utf8_char_len(b);
        if (m < 2 || m > 4 || b < 0xC2 || b > 0xF4 || i + (size_t)m > n) { i++; continue; }
        int ok = 1;
        for (int j = 1; j < m; j++)
            if (((unsigned char)s[i + (size_t)j] & 0xC0) != 0x80) ok = 0;
        if (ok && b == 0xE0 && (unsigned char)s[i + 1] < 0xA0) ok = 0;
        if (ok && b == 0xED && (unsigned char)s[i + 1] >= 0xA0) ok = 0;
        if (ok && b == 0xF0 && (unsigned char)s[i + 1] < 0x90) ok = 0;
        if (ok && b == 0xF4 && (unsigned char)s[i + 1] >= 0x90) ok = 0;
        if (ok) { memcpy(dst + k, s + i, (size_t)m); k += (size_t)m; }
        i += (size_t)m;
    }
    return k;
}

static TUI *g_tui = NULL;

/* 回调里的 ud 是指向 TUI 的指针；没给就用全局那一个 */
static TUI *取TUI(void *ud) { return ud ? (TUI *)ud : g_tui; }
static int g_inbox_fd = -1;   /* ~/.mxy/inbox 读端；EOF/EIO/被替换就重开 */
static int g_inbox_keep = -1; /* 自己占一个写端：没它时 poll 会一直 POLLHUP 空转 */
static char g_inbox_path[MAX_PATH_LEN * 2];
static volatile sig_atomic_t g_winch = 0;

/* 打开/重开入站 FIFO。O_RDONLY 是纯读者，不会把外部写入的数据吞掉。 */
static int 入站打开(void) {
    if (!g_inbox_path[0]) return -1;

    if (g_inbox_fd >= 0) { close(g_inbox_fd); g_inbox_fd = -1; }
    g_inbox_fd = open(g_inbox_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (g_inbox_fd < 0) return -1;

    struct stat st;
    if (fstat(g_inbox_fd, &st) != 0 || !S_ISFIFO(st.st_mode)) {
        close(g_inbox_fd); g_inbox_fd = -1;
        return -1;
    }

    /*
     * 占位写端：让外部 `echo > inbox` 永远有读者（不会 ENXIO），
     * 也避免「写端全关」时 poll 立刻返回 POLLHUP 把界面转成死循环。
     */
    if (g_inbox_keep < 0)
        g_inbox_keep = open(g_inbox_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (g_inbox_keep < 0) {
        close(g_inbox_fd); g_inbox_fd = -1;
        return -1;
    }
    return g_inbox_fd;
}

static void 入站关闭(void) {
    if (g_inbox_fd >= 0) { close(g_inbox_fd); g_inbox_fd = -1; }
    if (g_inbox_keep >= 0) { close(g_inbox_keep); g_inbox_keep = -1; }
}

/*
 * 自愈：fd 坏了（fstat 失败）或路径被重新创建（inode 变了）就重开。
 * 不再「一次打开用到死」——那正是 8.4.25 里断网恢复后收不到补发的原因。
 */
static void 入站自检(void) {
    if (g_inbox_fd < 0 || !g_inbox_path[0]) return;
    struct stat 当前, 路径;
    if (fstat(g_inbox_fd, &当前) != 0) { 入站打开(); return; }
    if (lstat(g_inbox_path, &路径) == 0 &&
        (当前.st_dev != 路径.st_dev || 当前.st_ino != 路径.st_ino)) {
        入站打开();
    }
}

static double 现在秒2(void);
static void 重绘(TUI *t);

static const char *等待文案(const TUI *t) {
    return t->theme.思考显示 == 思考关闭 ? "等待回复" : t->theme.思考中;
}

/* 等了 已等 秒，该显示哪句提示（配置里秒数最大的那条）。静态缓冲，调一次用一次 */
static const char *等回复提示(const TUI *t, double 已等) {
    static char 缓冲[128];
    int 选中 = -1;
    for (int i = 0; i < 4; i++) {
        if (t->theme.等阈值[i] > 0 && 已等 > t->theme.等阈值[i]) {
            if (选中 < 0 || t->theme.等阈值[i] > t->theme.等阈值[选中]) 选中 = i;
        }
    }
    if (选中 < 0) return "";
    snprintf(缓冲, sizeof(缓冲), "  %s", t->theme.等提示[选中]);
    return 缓冲;
}

/* ============================================================
 * 9.1.6 输入框光标：字节偏移永远落在 UTF-8 字符边界上
 * ============================================================ */

/* pos 前面那个字符的起始字节（pos<=0 返回 0） */
static int 前一字符起(const TUI *t, int pos) {
    if (pos > t->input_len) pos = t->input_len;
    if (pos <= 0) return 0;
    int i = pos - 1;
    while (i > 0 && ((unsigned char)t->input[i] & 0xC0) == 0x80) i--;
    return i;
}

/* Ctrl+W：删掉光标前一个词（连着的空格一起删） */
static void 删前一词(TUI *t) {
    int p = t->input_pos;
    while (p > 0 && t->input[p - 1] == ' ') p--;
    while (p > 0 && t->input[p - 1] != ' ' && t->input[p - 1] != '\n') p--;
    if (p == t->input_pos) return;
    memmove(t->input + p, t->input + t->input_pos, (size_t)(t->input_len - t->input_pos) + 1);
    t->input_len -= t->input_pos - p;
    t->input_pos = p;
}

/* pos 这个字符之后的偏移（pos>=input_len 返回 input_len） */
static int 后一字符末(const TUI *t, int pos) {
    if (pos < 0) pos = 0;
    if (pos >= t->input_len) return t->input_len;
    int n = utf8_char_len((unsigned char)t->input[pos]);
    if (n < 1) n = 1;
    if (pos + n > t->input_len) n = t->input_len - pos;
    return pos + n;
}

/* 回车提交时压进历史（同样的连着不重复存，最多 20 条） */
static void 压输入历史(TUI *t, const char *s) {
    if (!s || !*s) { t->历史位 = -1; return; }
    if (t->历史数 > 0 && !strcmp(t->输入历史[t->历史数 - 1], s)) { t->历史位 = -1; return; }
    if (t->历史数 >= 20) {
        memmove(t->输入历史[0], t->输入历史[1], sizeof(t->输入历史[0]) * 19);
        t->历史数 = 19;
    }
    snprintf(t->输入历史[t->历史数], sizeof(t->输入历史[0]), "%s", s);
    t->历史数++;
    t->历史位 = -1;
}

/* 方向 -1 = 更旧的，+1 = 更新的；翻过最新那条就清空输入框 */
static void 翻输入历史(TUI *t, int 方向) {
    if (t->历史数 <= 0) return;
    int 位;
    if (t->历史位 < 0) {
        if (方向 > 0) return;              /* 没在翻历史时按 ↓ 不动 */
        位 = t->历史数 - 1;                /* 第一次按 ↑：最新那条 */
    } else {
        位 = t->历史位 + 方向;
        if (位 < 0) 位 = 0;
        if (位 >= t->历史数) {
            t->历史位 = -1;
            t->input[0] = '\0';
            t->input_len = 0;
            t->input_pos = 0;
            重绘输入(t);
            return;
        }
    }
    t->历史位 = 位;
    snprintf(t->input, sizeof(t->input), "%s", t->输入历史[位]);
    t->input_len = (int)strlen(t->input);
    t->input_pos = t->input_len;
    重绘输入(t);
}

static void 窗口变了(int sig) {
    (void)sig;
    g_winch = 1;
}

volatile sig_atomic_t ui_exit_signal;
static volatile sig_atomic_t wake_writer = -1;
static int wake_reader = -1;

static void request_exit(int sig) {
    int saved_errno = errno;
    if (!ui_exit_signal) ui_exit_signal = sig;
    if (wake_writer >= 0) {
        unsigned char byte = 1;
        (void)write((int)wake_writer, &byte, 1);
    }
    errno = saved_errno;
}

int ui_install_exit_signals(void) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0 || fcntl(fds[i], F_SETFL, O_NONBLOCK) < 0) {
            close(fds[0]); close(fds[1]);
            return -1;
        }
    }
    wake_reader = fds[0];
    wake_writer = fds[1];
    struct sigaction sa = {0};
    sa.sa_handler = request_exit;
    sigfillset(&sa.sa_mask);
    return sigaction(SIGTERM, &sa, NULL) || sigaction(SIGHUP, &sa, NULL) ||
           sigaction(SIGINT, &sa, NULL) ? -1 : 0;
}

/* The pipe stays readable after the first signal, including during cleanup. */
static int wait_for_input(int ms) {
    struct pollfd fds[] = {
        {STDIN_FILENO, POLLIN, 0},
        {wake_reader,  POLLIN, 0},
        {g_inbox_fd,   POLLIN, 0},
    };
    nfds_t n = g_inbox_fd >= 0 ? 3 : 2;
    if (ui_exit_signal) return -1;
    int rc = poll(fds, n, ms);
    if (ui_exit_signal || fds[1].revents) return -1;
    return rc;
}

/*
 * 终端尺寸变了没？只比较，不改状态（改状态由算布局做）。
 * 安卓切前台、键盘弹收时 SIGWINCH 经常丢，所以必须主动查。
 */
static int 该重排(TUI *t) {
    int r = 0, c = 0;
    term_size(&r, &c);
    if (r <= 0 || c <= 0) return 0;      /* 查到假值就当没变，别按错尺寸画 */
    if (r > 500 || c > 500) return 0;    /* 明显是脏数据 */
    if (r == t->rows && c == t->cols) return 0;
    t->补画至 = 现在秒2() + 0.4;         /* 尺寸还会再变一次，补一帧 */
    return 1;
}

void ui_tick(void) {
    TUI *t = g_tui;
    if (!t) return;

    if (ui_exit_signal) {
        t->退出 = 1;
        g_llm_abort = 1;
        return;
    }
    int 要画 = 0;
    if (g_winch) {
        t->补画至 = 现在秒2() + 0.35;
        g_winch = 0;
        term_clear();
        要画 = 1;
    }

    /*
     * 关键：忙的时候（等模型、跑工具）主循环根本没在跑，
     * 尺寸轮询如果只在主循环里，就会“几秒后才好”。
     * 这里也每 0.4 秒查一次，发现变了立刻整屏重画。
     */
    static double 上次查 = 0;
    double 此刻 = 现在秒2();
    if (此刻 - 上次查 > 0.4) {
        上次查 = 此刻;
        if (!要画 && 该重排(t)) {
            term_clear();
            要画 = 1;
        }
    }
    /* 恢复/尺寸刚变时补一帧，防止第一帧拿到过渡尺寸 */
    if (t->补画至 > 0 && 此刻 >= t->补画至) {
        t->补画至 = 0;
        term_clear();
        要画 = 1;
    }
    if (t->看日志) {
        if (strcmp(t->state, "数据视图 · Tab 返回") != 0) {
            snprintf(t->state, sizeof(t->state), "数据视图 · Tab 返回");
            要画 = 1;
        }
    } else if (t->busy) {
        double now = 此刻;
        double 已等 = t->请求开始 > 0 ? now - t->请求开始 : 0;
        char 新[96];

        if (t->排队数 > 0) {
            snprintf(新, sizeof(新), "插话排队 %d 条", t->排队数);
        } else if (t->tool_running) {
            snprintf(新, sizeof(新), "执行中 %ds", (int)(now - t->tool_start));
        } else if (!t->首字已到 || t->thinking_on) {
            /* 顺带说明当前的思考强度：high 时慢是正常的 */
            /* 保底心跳：哪怕服务端一个字都没回，秒数也要一直动 */
            const char *补 = "";
            if (!t->首字已到) {
                /* 阈值和文案都在 界面.txt 的 等提示1~4 里（秒数最大的那条生效） */
                补 = 等回复提示(t, 已等);
            } else if (t->theme.思考显示 != 思考关闭)
                补 = "  Tab 看数据";
            snprintf(新, sizeof(新), "%s %ds%s", 等待文案(t), (int)已等, 补);
        } else {
            snprintf(新, sizeof(新), "回复中 %ds", (int)已等);
        }

        if (strcmp(新, t->state) != 0) {
            snprintf(t->state, sizeof(t->state), "%s", 新);
            要画 = 1;
        }
        /* 每 0.5 秒至少刷一次状态行，不依赖是否有新内容到达 */
        static double 上次强刷 = 0;
        if (now - 上次强刷 >= 0.5) { 上次强刷 = now; 要画 = 1; }
    }
    /*
     * 忙碌时的插话防抖：静下来 1 秒才把整段作为一条插话入队。
     * ui_tick 在等模型/跑工具期间每 200ms 被调一次，正好当定时器用。
     */
    /* 8.4.43：插话不再靠这个定时器入队（回车当场入队），
       仅保留对话区自动刷新。 */

    if (要画) 重绘(t);
}


/* 流式思考时别每个字都全屏重画，手机上会明显卡 */
static double 现在秒2(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1000000.0;
}

/* 8.4.43：回车后 ms 毫秒内还有字节在路上吗？
   有 = 这一串是整块粘贴/语音注入，不是“我说完了”。只看不读，不吃掉内容。 */
static int 紧接还有字节(int ms) {
    /* 只有交互终端才猜“还没说完”。管道/文件输入下
       poll 会因 EOF 立刻返回可读，那样就永远提交不了。 */
    if (!isatty(STDIN_FILENO)) return 0;
    struct pollfd pf = {STDIN_FILENO, POLLIN, 0};
    return poll(&pf, 1, ms) > 0 && (pf.revents & POLLIN);
}

/* ============================================================
 * 行缓冲
 * ============================================================ */

/* 只保留字符串末尾 n 字节（对齐 UTF-8 边界），用于滚动显示思考 */
static const char *utf8_tail(const char *s, size_t n) {
    size_t len = strlen(s);
    if (len <= n) return s;
    const char *p = s + len - n;
    while (((unsigned char)*p & 0xC0) == 0x80) p++;
    return p;
}

/* 只移除思考块，保留之后插入的消息 */
static void 移除思考行(TUI *t) {
    /* 只在真正画过思考块时删；用绝对起点，避免“尾部行数”在插入工具行后错删 */
    if (t->思考起始行 >= 0 && t->思考块行数 > 0) {
        int 起 = t->思考起始行;
        int 止 = 起 + t->思考块行数;
        if (止 > t->line_count) 止 = t->line_count;
        for (int i = 起; i < 止; i++) free(t->lines[i].text);
        memmove(t->lines + 起, t->lines + 止,
                sizeof(Line) * (size_t)(t->line_count - 止));
        t->line_count -= (止 - 起);
        if (t->scroll > t->line_count) t->scroll = t->line_count;
    }
    t->思考起始行 = -1;
    t->思考块行数 = 0;
}

static void 折叠思考(TUI *t) {
    移除思考行(t);
    sb_clear(&t->思考显示);
    t->thinking_on = 0;
}

static void 加一行(TUI *t, const char *text, int color) {
    if (t->line_count >= t->line_cap) {
        int cap = t->line_cap ? t->line_cap * 2 : 256;
        Line *p = realloc(t->lines, sizeof(Line) * (size_t)cap);
        if (!p) return;
        t->lines = p;
        t->line_cap = cap;
    }
    char *copy = str_dup(text ? text : "");
    if (!copy) return;
    if (t->line_count == 4000) {
        int drop = 256;
        for (int i = 0; i < drop; i++) free(t->lines[i].text);
        t->line_count -= drop;
        memmove(t->lines, t->lines + drop, sizeof(Line) * (size_t)t->line_count);
        if (t->live_on) t->live_start = t->live_start > drop ? t->live_start - drop : 0;
        if (t->思考起始行 >= 0) {
            int end = t->思考起始行 + t->思考块行数;
            t->思考起始行 = t->思考起始行 > drop ? t->思考起始行 - drop : 0;
            t->思考块行数 = end > drop ? end - drop - t->思考起始行 : 0;
        }
        if (t->scroll > t->line_count) t->scroll = t->line_count;
    }
    t->lines[t->line_count++] = (Line){copy, color};
}

/* 单个字符占几列：框线/制表符（U+2500–U+25FF）在终端里占 1 列 */
static int 字符宽(const char *p, int n) {
    if (n == 3) {
        unsigned cp = ((unsigned)p[0] & 0x0F) << 12 |
                      ((unsigned)p[1] & 0x3F) << 6 | (p[2] & 0x3F);
        if (cp >= 0x2500 && cp <= 0x25FF) return 1;
    }
    return n >= 3 ? 2 : 1;
}

/* 折满一行就换下一行；续行先挂着缩进，真正写字前才补，空行不留空格 */
static void 折一行(TUI *t, StrBuf *cur, int color, int *当前宽, int *待缩, int 缩) {
    加一行(t, cur->data, color);
    sb_clear(cur);
    *当前宽 = 0;
    *待缩 = 缩;
}

static void 补缩进(StrBuf *cur, int *当前宽, int *待缩) {
    while (*待缩 > 0) { sb_append_char(cur, ' '); (*当前宽)++; (*待缩)--; }
}

static void 加折行(TUI *t, const char *prefix, const char *text, int color) {
    int 宽 = t->cols - 2;
    if (宽 < 10) 宽 = 10;

    /* 续行缩进由 界面.txt「续行缩进」决定：顶格 / 前缀（跟前缀同宽）/ 数字（固定列数） */
    int 缩 = 0;
    if (t->theme.续行缩进模式 == 1) 缩 = prefix ? display_width(prefix) : 0;
    else if (t->theme.续行缩进模式 == 2) 缩 = t->theme.续行缩进列;
    if (缩 > 宽 / 2) 缩 = 0;

    StrBuf cur;
    sb_init(&cur);
    if (prefix) sb_append(&cur, prefix);

    int 当前宽 = display_width(cur.data);
    int 待缩 = 0;
    const char *p = text ? text : "";

    while (*p) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n') {
            加一行(t, cur.data, color);
            sb_clear(&cur);
            当前宽 = 0;
            待缩 = 缩;
            p++;
            continue;
        }
        if (c == '\r') { p++; continue; }

        /*
         * 工具输出、网页、日志里经常带 ANSI 转义（颜色、清屏、改标题）。
         * 原样吐给终端会花屏，甚至能把确认提示“画”成别的内容。
         * 这里统一剥掉：CSI（ESC [ … 终止符）、OSC（ESC ] … BEL/ST）。
         */
        if (c == 0x1b) {
            p++;
            if (*p == '[') {
                p++;
                while (*p && !((unsigned char)*p >= 0x40 && (unsigned char)*p <= 0x7e)) p++;
                if (*p) p++;
            } else if (*p == ']') {
                p++;
                while (*p && *p != '\a' && !(*p == 0x1b && p[1] == '\\')) p++;
                if (*p == '\a') p++;
                else if (*p == 0x1b && p[1] == '\\') p += 2;
            } else if (*p) {
                p++;
            }
            continue;
        }

        /* 其它 C0 控制符（\t 除外）显示成空格，\t 当成 4 列 */
        if (c == '\t') {
            补缩进(&cur, &当前宽, &待缩);
            int add = 4 - (当前宽 % 4);
            while (add-- > 0 && 当前宽 + 待缩 < 宽) { sb_append_char(&cur, ' '); 当前宽++; }
            p++;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            if (当前宽 + 待缩 + 1 > 宽 && 当前宽 + 待缩 > 0) 折一行(t, &cur, color, &当前宽, &待缩, 缩);
            补缩进(&cur, &当前宽, &待缩);
            sb_append_char(&cur, ' ');
            当前宽++;
            p++;
            continue;
        }

        int n = utf8_next((const unsigned char *)p);
        int cw = 字符宽(p, n);

        if (当前宽 + 待缩 + cw > 宽 && 当前宽 + 待缩 > 0) 折一行(t, &cur, color, &当前宽, &待缩, 缩);
        补缩进(&cur, &当前宽, &待缩);
        sb_append_len(&cur, p, (size_t)n);
        当前宽 += cw;
        p += n;
    }
    if (cur.len || !text || !*text) 加一行(t, cur.data, color);
    sb_free(&cur);
}

/*
 * 显示层剥掉 markdown 的记号：** 删掉、行首 #+ 删掉、行首 - 保留。
 * 只影响屏幕上的样子，存盘和发给模型的原文一个字不动。
 */
static void 剥markdown(const char *text, StrBuf *out) {
    sb_clear(out);
    if (!text) return;
    const char *p = text;
    int 行首 = 1;
    while (*p) {
        if (*p == '\n') { sb_append_char(out, *p++); 行首 = 1; continue; }
        if (行首) {
            const char *q = p;
            while (*q == '#') q++;
            if (q > p && (*q == ' ' || *q == '\t')) { p = q + 1; continue; }
            行首 = 0;
        }
        if (p[0] == '*' && p[1] == '*') { p += 2; continue; }
        sb_append_char(out, *p++);
    }
}

/* 从第 start 行起全部丢掉（流式重画用） */
static void 删到行(TUI *t, int start) {
    if (start < 0) start = 0;
    if (start >= t->line_count) return;
    for (int i = start; i < t->line_count; i++) free(t->lines[i].text);
    t->line_count = start;
    if (t->scroll > t->line_count) t->scroll = t->line_count;
}

/* ============================================================
 * 布局
 * ============================================================ */

/*
 * 把一串片段按显示宽度折成多行（够宽就并排，不够就往下叠）。
 * 用于状态行和指标栏：宁可多占一行，也不横向溢出框外。
 */
static int 折片段(char 行[][512], int 上限, int 宽,
                   const char **片段, int 片段数) {
    int 行数 = 0;
    int 当前 = 0;
    行[0][0] = '\0';

    for (int i = 0; i < 片段数; i++) {
        if (!片段[i] || !*片段[i]) continue;
        int w = display_width(片段[i]);
        int 需要 = (当前 ? 3 : 0) + w;

        if (当前 && 当前 + 需要 > 宽) {
            if (行数 + 1 >= 上限) {
                /* 装不下：返回「上限+1」作为信号，由调用方整项丢弃。
                 * 绝不能写「…」再返回上限，否则调用方会误判为装得下。 */
                return 上限 + 1;
            }
            行数++;
            行[行数][0] = '\0';
            当前 = 0;
            需要 = w;
        }
        if (!当前) {
            当前 = w;
            snprintf(行[行数], 512, "%s", 片段[i]);
        } else {
            size_t l = strlen(行[行数]);
            snprintf(行[行数] + l, 512 - l, "   %s", 片段[i]);
            当前 += 需要;
        }
    }
    return 行数 + 1;
}


/*
 * 状态行：按「状态栏格式」拼。
 * 占位符：{工程} {状态} {轮} {中断} {退出}
 * 只做字符串替换，不求值；宽不够自动折行，最多 2 行。
 */
/* 按显示宽度截断（中文算 2 列）。 */
static char *按宽截断(const char *s, int cols) {
    StrBuf sb;
    sb_init(&sb);
    int 已 = 0;
    const char *p = s ? s : "";
    while (*p) {
        int n = utf8_next((const unsigned char *)p);
        int w = 字符宽(p, n);
        if (w <= 0) w = 1;
        if (已 + w > cols) break;
        sb_append_len(&sb, p, (size_t)n);
        已 += w;
        p += n;
    }
    return sb_take(&sb);
}

/* 把一段文字裁/补到固定显示宽度：右侧补空格，保证后续字段位置不跳。 */
static char *定宽(const char *s, int cols) {
    char *cut = 按宽截断(s, cols);
    if (!cut) return str_dup("");
    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, cut);
    free(cut);
    int 当前 = display_width(sb.data ? sb.data : "");
    for (int i = 当前; i < cols; i++) sb_append_char(&sb, ' ');
    return sb_take(&sb);
}

/* 状态栏：窄屏固定两层，只上下叠、不左右挤。
 *   第一层：📁 工程      ● 状态
 *   第二层：第 N 轮      [ESC 中断]   [^C 退出]
 * 每层按固定列位摆放，字段本身不会被切开；放不下时整段去掉并留「…」。 */
static int 排状态(TUI *t, char 行[][512]) {
    int 宽 = (t->有面板 && t->有竖线) ? t->cols - 2 : t->cols;
    if (宽 < 8) 宽 = 8;

    const char *工程字 = t->sess->当前工程[0] ? t->sess->当前工程 : "（未选工程）";
    char 轮次[32];
    snprintf(轮次, sizeof(轮次), "第 %d 轮", t->sess->已用轮数);

    /* 第一层：工程占固定 12 列，状态接在后面 */
    char *左 = 定宽(工程字, 12);
    char 左段[96];
    snprintf(左段, sizeof(左段), "📁 %s", 左 ? 左 : "");
    free(左);
    int 左宽 = display_width(左段);
    int 右可用 = 宽 - 左宽 - 1;
    if (右可用 < 6) {                      /* 太窄：状态整段放弃 */
        snprintf(行[0], 512, "%s", 左段);
        if ((int)strlen(左段) && (int)display_width(左段) > 宽) 行[0][0] = '\0';
    } else {
        char *状态 = 按宽截断(t->state, 右可用 - 2);
        snprintf(行[0], 512, "%s ● %s", 左段, 状态 ? 状态 : "");
        free(状态);
    }

    /* 第二层：轮次 / 中断 / 退出，按优先级整段保留 */
    size_t l = 0;
    行[1][0] = '\0';
    char *轮 = 定宽(轮次, 9);
    if (轮) { snprintf(行[1], 512, "%s", 轮); free(轮); }
    l = strlen(行[1]);
    const char *中断 = t->theme.中断文案;
    const char *退出 = "[^C 退出]";
    if (display_width(行[1]) + 2 + display_width(中断) <= 宽)
        snprintf(行[1] + l, 512 - l, "  %s", 中断);
    l = strlen(行[1]);
    if (display_width(行[1]) + 2 + display_width(退出) <= 宽)
        snprintf(行[1] + l, 512 - l, "  %s", 退出);

    return 2;
}

/* token 数按量级换单位：小于 1000 原样，千位用 K，百万位用 M */
static void 格式token(char *out, size_t n, int v, const char *单位) {
    if (!strcmp(单位, "K"))       {
        if (v >= 100000) snprintf(out, n, "%.0fK", v / 1000.0);
        else             snprintf(out, n, "%.1fK", v / 1000.0);
        return;
    }
    if (!strcmp(单位, "M"))       { snprintf(out, n, "%.2fM", v / 1000000.0); return; }
    /* auto：按量级自动换单位 */
    if (v < 1000)                 snprintf(out, n, "%d", v);
    else if (v < 1000000)         snprintf(out, n, "%.1fK", v / 1000.0);
    else                          snprintf(out, n, "%.2fM", v / 1000000.0);
}

/*
 * 按分隔符切一段列表（逗号、全角逗号、空格）。
 * 不能用 strtok：分隔符集里放全角逗号会按字节切，把汉字劈成两半
 * （"缓存" = E7 BC 93，其中的 BC 正好是 "，" 的一个字节）。
 */
static char *下一个项(char **pp) {
    char *p = *pp;
    if (!p || !*p) { *pp = NULL; return NULL; }
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { *pp = NULL; return NULL; }

    char *start = p;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == ',') { *p = '\0'; *pp = p + 1; return start; }
        if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBC &&
            (unsigned char)p[2] == 0x8C) {          /* 全角逗号 */
            p[0] = '\0'; *pp = p + 3; return start;
        }
        p++;
    }
    *pp = NULL;
    return start;
}

/* 每个可选指标至多独占一行。布局和绘制共享相同的缓冲区类型。 */
enum { 指标数 = 11 };
typedef struct { char 行[指标数][512]; } 指标行组;

static int 排指标(TUI *t, 指标行组 *rows, int 上限) {
    Session *s = t->sess;
    Config  *c = t->cfg;

    if (上限 <= 0) return 0;
    if (上限 > 指标数) 上限 = 指标数;
    int 预算 = compress_input_budget(c);
    long long 已用 = session_context_used(s);
    double r = (double)已用 / 预算;

    /* 三档阈值都按预算算，跟上下文清理/归档用的是同一个分母 */
    const char *标记 = "";
    if (r >= c->archive_at) 标记 = " [将归档]";
    else if (r >= c->clean_at) 标记 = " [将清理]";
    else if (r >= c->prompt_at) 标记 = " [建议写交接]";

    char a[200], b[64] = "缓存命中 —", e[64], f[64] = "速度 —";
    char g[64] = "首字 —", h[64], 未命中[64], 数字[32] = "—";
    snprintf(a, sizeof(a), "上下文 %.1fK/%.1fK %.1f%%",
             已用 / 1000.0, 预算 / 1000.0, r * 100.0);
    char 窗口字[32], 标记字[32];
    snprintf(窗口字, sizeof(窗口字), "窗口 %dK", c->context_k);
    snprintf(标记字, sizeof(标记字), "%s", 标记);
    if (s->缓存用量已知) {
        double 缓存率 = s->输入 ? 100.0 * s->缓存 / s->输入 : 0.0;
        snprintf(b, sizeof(b), "缓存命中 %.1f%%", 缓存率);
        格式token(数字, sizeof(数字), s->输入 - s->缓存, t->theme.数字单位);
        if (s->输入 > 0)
            snprintf(未命中, sizeof(未命中), "未命中 %s %.1f%%", 数字,
                     100.0 * (s->输入 - s->缓存) / s->输入);
        else
            snprintf(未命中, sizeof(未命中), "未命中 %s", 数字);
    } else {
        snprintf(未命中, sizeof(未命中), "未命中 %s", 数字);
    }
    格式token(数字, sizeof(数字), s->输出, t->theme.数字单位);
    snprintf(e, sizeof(e), "输出 %s", 数字);
    if (s->有首字) {
        snprintf(g, sizeof(g), "首字 %.2fs", s->首字);
        if (s->速度 >= 0) snprintf(f, sizeof(f), "速度 %.1f tok/s", s->速度);
    }
    格式token(数字, sizeof(数字), (int)(预算 * c->archive_at), t->theme.数字单位);
    snprintf(h, sizeof(h), "归档阈值 %s", 数字);

    /*
     * 指标栏显示哪些项由 配置/界面.txt 的「指标栏显示」决定，
     * 逗号分隔；写错的项直接忽略，不会崩也不会吞内容。
     */
    const char *全部[指标数] = {a, b, e, f, g, h, c->model, c->reasoning, 未命中, 窗口字, 标记字};
    static const char *键[指标数] = {"上下文", "缓存", "输出", "速度", "首字", "阈值", "模型", "思考", "未命中", "窗口", "标记"};
    /* 旧叫法继续认，避免老配置失效（「入」是删掉的「读取」项，写了直接忽略） */
    static const char *旧名[指标数] = {"", "缓存命中", "出", "", "", "归档阈值", "", "", "未命中输入", "", ""};
    const char *片段[指标数];
    int 选中[指标数];
    int 数 = 0;

    char 选择[256];
    snprintf(选择, sizeof(选择), "%s", t->theme.指标显示);
    char *游标 = 选择;
    char *tok = NULL;
    while (数 < 指标数 && (tok = 下一个项(&游标)) != NULL) {
        for (int i = 0; i < 指标数; i++) {
            if (!strcmp(tok, 键[i]) || (*旧名[i] && !strcmp(tok, 旧名[i]))) { 片段[数++] = 全部[i]; 选中[数 - 1] = i; break; }
        }
    }
    if (数 == 0) { 片段[0] = a; 片段[1] = b; 选中[0] = 0; 选中[1] = 1; 数 = 2; }

    /* 窗口和阈值标记默认跟着上下文走：老配置没写也会显示。 */
    int 有上下文 = 0, 有窗口 = 0, 有标记 = 0;
    for (int i = 0; i < 数; i++) {
        if (选中[i] == 0) 有上下文 = 1;
        if (选中[i] == 9) 有窗口 = 1;
        if (选中[i] == 10) 有标记 = 1;
    }
    if (有上下文 && !有窗口 && 数 < 指标数) { 片段[数] = 窗口字; 选中[数++] = 9; }
    if (有上下文 && !有标记 && *标记 && 数 < 指标数) { 片段[数] = 标记字; 选中[数++] = 10; }

    int 宽 = (t->有面板 && t->有竖线) ? t->cols - 2 : t->cols;
    int n = 折片段(rows->行, 上限, 宽, 片段, 数);
    if (n <= 上限) return n < 1 ? 1 : n;

    /*
     * 高度不够就整项丢弃，绝不截断成「…」。
     * 先丢最不重要的：模型 → 阈值 → 未命中 → 标记 → 窗口 → 首字 → 速度 → 输出 → 缓存命中 → 上下文。
     */
    static const int 丢弃顺序[] = {6, 5, 8, 10, 9, 4, 3, 2, 1, 0};
    for (size_t k = 0; k < sizeof(丢弃顺序) / sizeof(丢弃顺序[0]) && 数 > 1; k++) {
        int 目标 = 丢弃顺序[k];
        int at = -1;
        for (int i = 0; i < 数; i++) if (选中[i] == 目标) { at = i; break; }
        if (at < 0) continue;
        for (int i = at; i + 1 < 数; i++) { 片段[i] = 片段[i + 1]; 选中[i] = 选中[i + 1]; }
        数--;
        n = 折片段(rows->行, 上限, 宽, 片段, 数);
        if (n <= 上限) return n;
    }
    return n < 1 ? 1 : n;
}

/* 按 UI_STYLE 选一套框线，只作用于交互面板，输出区不动 */
static void 选框线(TUI *t) {
    const char *样式 = t->cfg->ui_style;
    snprintf(t->框v, sizeof(t->框v), "│");
    snprintf(t->框h, sizeof(t->框h), "─");
    snprintf(t->框tl, sizeof(t->框tl), "┌");
    snprintf(t->框tr, sizeof(t->框tr), "┐");
    snprintf(t->框bl, sizeof(t->框bl), "└");
    snprintf(t->框br, sizeof(t->框br), "┘");
    snprintf(t->框ml, sizeof(t->框ml), "├");
    snprintf(t->框mr, sizeof(t->框mr), "┤");
    t->有竖线 = 1;
    t->有标签 = 0;

    if (!strcmp(样式, "round")) {
        snprintf(t->框tl, sizeof(t->框tl), "╭");
        snprintf(t->框tr, sizeof(t->框tr), "╮");
        snprintf(t->框bl, sizeof(t->框bl), "╰");
        snprintf(t->框br, sizeof(t->框br), "╯");
    } else if (!strcmp(样式, "double")) {
        snprintf(t->框v, sizeof(t->框v), "║");
        snprintf(t->框h, sizeof(t->框h), "═");
        snprintf(t->框tl, sizeof(t->框tl), "╔");
        snprintf(t->框tr, sizeof(t->框tr), "╗");
        snprintf(t->框bl, sizeof(t->框bl), "╚");
        snprintf(t->框br, sizeof(t->框br), "╝");
        snprintf(t->框ml, sizeof(t->框ml), "╠");
        snprintf(t->框mr, sizeof(t->框mr), "╣");
    } else if (!strcmp(样式, "rule")) {
        snprintf(t->框v, sizeof(t->框v), "");
        t->有竖线 = 0;
        snprintf(t->框tl, sizeof(t->框tl), "");
        snprintf(t->框tr, sizeof(t->框tr), "");
        snprintf(t->框bl, sizeof(t->框bl), "");
        snprintf(t->框br, sizeof(t->框br), "");
        snprintf(t->框ml, sizeof(t->框ml), "");
        snprintf(t->框mr, sizeof(t->框mr), "");
        snprintf(t->框bl, sizeof(t->框bl), "");
        snprintf(t->框br, sizeof(t->框br), "");
    } else if (!strcmp(样式, "label")) {
        t->有标签 = 1;
    } else if (!strcmp(样式, "slim")) {
        /* 只有竖线和底下两条横线，最省高度 */
        snprintf(t->框tl, sizeof(t->框tl), "");
        snprintf(t->框tr, sizeof(t->框tr), "");
        snprintf(t->框ml, sizeof(t->框ml), "");
        snprintf(t->框mr, sizeof(t->框mr), "");
        snprintf(t->框bl, sizeof(t->框bl), "");
        snprintf(t->框br, sizeof(t->框br), "");
    }

    /* 8.3：单个框线字符可覆盖预设；留空 = 用预设 */
    Theme *th = &t->theme;
    if (th->面板横线[0]) snprintf(t->框h, sizeof(t->框h), "%s", th->面板横线);
    if (th->面板竖线[0]) snprintf(t->框v, sizeof(t->框v), "%s", th->面板竖线);
    if (th->面板左上[0]) snprintf(t->框tl, sizeof(t->框tl), "%s", th->面板左上);
    if (th->面板右上[0]) snprintf(t->框tr, sizeof(t->框tr), "%s", th->面板右上);
    if (th->面板左下[0]) snprintf(t->框bl, sizeof(t->框bl), "%s", th->面板左下);
    if (th->面板右下[0]) snprintf(t->框br, sizeof(t->框br), "%s", th->面板右下);
    if (th->面板左中[0]) snprintf(t->框ml, sizeof(t->框ml), "%s", th->面板左中);
    if (th->面板右中[0]) snprintf(t->框mr, sizeof(t->框mr), "%s", th->面板右中);
}

/* 面板里的一横行：左端 + 横线（可带区域名）+ 右端 */
static void 画横线(TUI *t, int row, const char *l,
                    const char *r, const char *label) {
    int 内宽 = t->cols - 2;
    if (内宽 < 1) 内宽 = 1;

    StrBuf sb;
    sb_init(&sb);
    if (t->有竖线) sb_append(&sb, l ? l : "");
    if (label && *label) {
        sb_printf(&sb, "%s %s ", t->框h, label);
        int 已有 = display_width(sb.data);
        int 补 = 内宽 - 已有;
        if (补 < 0) 补 = 0;
        for (int i = 0; i < 补; i++) sb_append(&sb, t->框h);
    } else {
        for (int i = 0; i < 内宽; i++) sb_append(&sb, t->框h);
    }
    if (t->有竖线) sb_append(&sb, r ? r : "");

    term_goto(row, 0);
    char fitted[4096];
    term_fit(sb.data ? sb.data : "", t->cols, fitted, sizeof(fitted));
    printf("%s%s%s", t->theme.系统, fitted, t->theme.重置);
    sb_free(&sb);
}

/* 面板内容行的左右竖线 */
static void 画竖边(TUI *t, int row) {
    if (!t->有面板 || !t->有竖线) return;
    if (row == t->input_row && !t->theme.输入竖线) return;
    term_goto(row, 0);
    printf("%s%s%s", t->theme.系统, t->框v, t->theme.重置);
    term_goto(row, t->cols - 1);
    printf("%s%s%s", t->theme.系统, t->框v, t->theme.重置);
}

static void 算布局(TUI *t) {
    int 旧行 = t->rows, 旧列 = t->cols;
    term_size(&t->rows, &t->cols);
    if (t->rows < 6) t->rows = 6;
    if (t->cols < 20) t->cols = 20;

    选框线(t);

    char 缓冲[8][512];
    t->status_h = t->theme.状态栏开关 ? 排状态(t, 缓冲) : 0;
    指标行组 metrics;
    t->有面板 = (t->rows >= 12) && t->有竖线;
    t->metric_h = t->theme.指标栏开关 ? 排指标(t, &metrics, 指标数) : 0;

    /*
     * 键盘一弹出来终端就变矮。这里按“先砍指标、再砍标签、最后砍面板”
     * 依次降级，保证输入框和至少一行对话始终留在屏内。
     * 注意不能改 t->有竖线（那是样式开关），只用局部量算。
     */
    int 面板 = (t->rows >= 12) && t->有竖线;
    int 标签 = 面板 && t->有标签;
    int st_h = t->status_h;
    int m_h  = t->metric_h;

    /* 基础高度 = 面板框线 + 输入 + 状态 + 标签 + 指标 + 底框 */
    int 基础 = 面板 ? (1 + 1 + 1 + st_h + (标签 ? 1 : 0) + m_h + 1)
                    : (1 + st_h + m_h);

    /*
     * 屏幕太矮时按「窄屏收缩顺序」逐级降级。
     * 默认 指标 → 标签 → 面板：先压指标，再去分区标签，最后收面板。
     * 顺序写错/写漏都只影响降级效果，不会崩。
     */
    if (基础 > t->rows - 3) {
        char 顺序[64];
        snprintf(顺序, sizeof(顺序), "%s", t->theme.窄屏收缩顺序);
        char *游标 = 顺序;
        char *项 = NULL;
        while (基础 > t->rows - 3 && (项 = 下一个项(&游标)) != NULL) {
            if (!strcmp(项, "指标")) {
                if (m_h <= 1) continue;
                m_h--;
            } else if (!strcmp(项, "标签")) {
                if (!标签) continue;
                标签 = 0;
            } else if (!strcmp(项, "面板")) {
                if (!面板) continue;
                面板 = 0;
            } else {
                continue;
            }
            基础 = 面板 ? (1 + 1 + 1 + st_h + (标签 ? 1 : 0) + m_h + 1)
                        : (1 + st_h + m_h);
        }

        if (基础 > t->rows - 3) {          /* 还挤：强制最简 */
            标签 = 0;
            if (st_h > 1) st_h = 1;
            基础 = 面板 ? (1 + 1 + 1 + st_h + m_h + 1) : (1 + st_h + m_h);
        }
        if (面板 && 基础 > t->rows - 3) {
            面板 = 0;
            基础 = 1 + st_h + m_h;
        }
        while (基础 > t->rows - 3 && m_h > 1) { m_h--; 基础--; }
    }

    t->有面板 = 面板;
    t->有标签 = 标签;
    t->status_h = st_h;
    t->metric_h = m_h;

    t->think_h = 0;
    t->chat_h = t->rows - 基础;
    if (t->chat_h < 1) t->chat_h = 1;

    /*
     * 只在“列数变了”时清屏重排。
     * 键盘弹出/收起只改行数，清屏会让整屏闪一下（输入框看着像消失），
     * 行数变化直接重画即可，旧内容会被新画面盖住。
     */
    if (旧行 > 0 && 旧列 != t->cols) {
        term_clear();
        t->scroll = 0;
    } else if (旧行 > 0 && 旧行 != t->rows) {
        t->scroll = 0;
    }

    int r = 0;
    t->chat_top = r;  r += t->chat_h;

    if (t->有面板) { t->panel_top = r; r += 1; }
    else t->panel_top = -1;

    t->input_row = r; r += 1;

    if (t->有面板) { t->panel_sep1 = r; r += 1; }
    else t->panel_sep1 = -1;

    t->status_row = r; r += t->status_h;

    if (t->有面板 && t->有标签) { t->panel_sep2 = r; r += 1; }
    else t->panel_sep2 = -1;

    t->metric_top = r; r += t->metric_h;

    if (t->有面板) { t->panel_bottom = r; r += 1; }
    else t->panel_bottom = -1;

    /* 最后兜底：行号绝不越出屏幕 */
    if (t->input_row > t->rows - 2) t->input_row = t->rows - 2;
    if (t->input_row < 0) t->input_row = 0;
    if (t->panel_bottom >= t->rows) t->panel_bottom = t->rows - 1;
    if (t->metric_top >= t->rows) t->metric_top = t->rows - 1;
    if (t->status_row >= t->rows) t->status_row = t->rows - 1;
}

static const char *颜色(TUI *t, int c) {
    switch (c) {
        case COL_USER: return t->theme.用户;
        case COL_AI:   return t->theme.AI;
        case COL_TOOL: return t->theme.工具;
        case COL_SYS:  return t->theme.系统;
        case COL_THINK: return t->theme.思考;
        case COL_DIM:  return t->theme.横线;   /* 分隔线颜色可配，默认淡 */
        default:       return t->theme.重置;
    }
}

/* 把 "48;5;236" 变成 "\033[48;5;236m" */
static void 造转义(char *out, size_t n, const char *params) {
    if (!params || !*params) { out[0] = '\0'; return; }
    snprintf(out, n, "\033[%sm", params);
    /* 关键：缓冲区不够时宁可留空串（= 不换色），也不能输出半个转义。
       半个 \033[38;5;11 会把后面所有输出都吞进参数里，正是“整屏不动”的来源。 */
    if (strlen(out) + 1 >= n) out[0] = '\0';
}

/* 允许基本色、亮色和 38/48;5;N，样式只能与颜色搭配，单独的 0 表示重置。 */
static int 合法SGR(const char *p) {
    int 参数[8];
    int 段数 = 0;
    for (;;) {
        int 值 = 0, 位 = 0;
        while (*p >= '0' && *p <= '9') {
            if (++位 > 3) return 0;
            值 = 值 * 10 + (*p++ - '0');
        }
        if (!位 || 值 > 255 || 段数 == 8) return 0;
        参数[段数++] = 值;
        if (!*p) break;
        if (*p++ != ';') return 0;
    }

    if (段数 == 1 && 参数[0] == 0) return 1;
    int 前景 = 0, 背景 = 0;
    for (int i = 0; i < 段数; i++) {
        int 值 = 参数[i];
        if (值 == 38 || 值 == 48) {
            if (i + 2 >= 段数 || 参数[i + 1] != 5) return 0;
            i += 2;  /* 色号已检查为 0–255 */
            if (值 == 38) 前景 = 1;
            else 背景 = 1;
        } else if ((值 >= 30 && 值 <= 37) || (值 >= 90 && 值 <= 97)) {
            前景 = 1;
        } else if ((值 >= 40 && 值 <= 47) || (值 >= 100 && 值 <= 107)) {
            背景 = 1;
        } else if (值 == 0) {
            前景 = 背景 = 0;
        } else if (值 == 39) {
            前景 = 0;
        } else if (值 == 49) {
            背景 = 0;
        } else if (!((值 >= 1 && 值 <= 9) || (值 >= 21 && 值 <= 29) ||
                     (值 >= 51 && 值 <= 55))) {
            return 0;
        }
    }
    return 前景 || 背景;
}

/* 日志只写已识别的键和默认值，避免把非法值中的终端控制符写到屏幕。 */
static void 设颜色(char *out, size_t n, const char *k, const char *v, const char *默认值) {
    if (!合法SGR(v)) {
        log_debug("界面.txt %s 颜色值非法，已退回默认 %s", k, 默认值);
        v = 默认值;
    }
    造转义(out, n, v);
}

static void 抄(char *out, size_t n, const char *v) {
    snprintf(out, n, "%s", v ? v : "");
}

static void 主题默认(Theme *th) {
    memset(th, 0, sizeof(*th));
    snprintf(th->重置, sizeof(th->重置), "%s", TC_RESET);
    造转义(th->用户, sizeof(th->用户), "36");
    造转义(th->AI, sizeof(th->AI), "32");
    造转义(th->工具, sizeof(th->工具), "33");
    造转义(th->系统, sizeof(th->系统), "90");
    造转义(th->思考, sizeof(th->思考), "90");
    造转义(th->横线, sizeof(th->横线), "90");
    造转义(th->状态栏, sizeof(th->状态栏), "1;97;48;5;236");
    造转义(th->指标栏, sizeof(th->指标栏), "90;48;5;236");
    造转义(th->强调, sizeof(th->强调), "96");
    造转义(th->输入, sizeof(th->输入), "96");

    th->分隔线开关 = 1;
    抄(th->用户分隔, sizeof(th->用户分隔), "──── 你 ────");
    抄(th->AI分隔, sizeof(th->AI分隔), "──── AI ────");
    抄(th->分隔线字符, sizeof(th->分隔线字符), "─");
    抄(th->分隔线宽度, sizeof(th->分隔线宽度), "full");

    抄(th->输入前缀, sizeof(th->输入前缀), "> ");
    抄(th->输入提示, sizeof(th->输入提示), "在这里打字…");
    抄(th->插话提示, sizeof(th->插话提示), "插话> ");

    抄(th->就绪文案, sizeof(th->就绪文案), "就绪");
    抄(th->中断文案, sizeof(th->中断文案), "[ESC 中断]");
    th->状态栏开关 = 1;
    th->指标栏开关 = 1;

    th->思考显示 = 思考滚动正文;
    抄(th->思考中, sizeof(th->思考中), "思考中");
    抄(th->思考完成, sizeof(th->思考完成), "思考完成 {秒}s · Tab 查看");

    /* 9.1.6 等回复时的提示（秒数 + 文案），按秒数从小到大 */
    th->等阈值[0] = 5;   抄(th->等提示[0], sizeof(th->等提示[0]), "仍在等待服务端…");
    th->等阈值[1] = 20;  抄(th->等提示[1], sizeof(th->等提示[1]), "网络可能较慢");
    th->等阈值[2] = 60;  抄(th->等提示[2], sizeof(th->等提示[2]), "仍在思考（高强度模型本就慢）");
    th->等阈值[3] = 120; 抄(th->等提示[3], sizeof(th->等提示[3]), "已等 2 分钟，可按 ESC 中断");
    th->会话条数 = 15;

    抄(th->指标显示, sizeof(th->指标显示), "未命中输入,上下文,模型,出,缓存,速度,首字,阈值");

    抄(th->标签输入, sizeof(th->标签输入), "输入");
    抄(th->标签状态, sizeof(th->标签状态), "状态");
    抄(th->标签指标, sizeof(th->标签指标), "指标");

    抄(th->状态栏格式, sizeof(th->状态栏格式),
       "📁 {工程}   ● {状态}   第 {轮} 轮   {中断}   {退出}");
    抄(th->数字单位, sizeof(th->数字单位), "auto");
    抄(th->命令排队文案, sizeof(th->命令排队文案),
       "系统: 命令已排队，本轮结束后执行：{命令}");

    th->面板左上[0] = th->面板右上[0] = th->面板左下[0] = th->面板右下[0] = '\0';
    th->面板横线[0] = th->面板竖线[0] = th->面板左中[0] = th->面板右中[0] = '\0';

    th->左边距 = 0;
    th->右边距 = 0;
    th->消息间隔行 = 0;
    th->续行缩进模式 = 0;
    th->续行缩进列 = 0;
    th->剥markdown = 1;
    抄(th->窄屏收缩顺序, sizeof(th->窄屏收缩顺序), "指标,标签,面板");
    th->输入竖线 = 1;
    th->输入上边框 = 1;
    th->输入下边框 = 1;
}

/*
 * 读 配置/界面.txt。没有这个文件就用默认色。
 * 值的写法和终端 SGR 参数一样：36、1;97、38;5;110、48;5;236。
 * 非法值一律退回默认并记日志，绝不让坏值进渲染路径。
 */
/* ---------- 界面.txt 解析：一张表 + 两个解析器 ---------- */

typedef enum {
    主题项_颜色,   /* 设颜色：非法值退回默认 */
    主题项_文本,   /* 抄 */
    主题项_开关,   /* config_parse_bool */
    主题项_数字,   /* atoi 后夹在 [下限, 上限] */
} 主题项类型;

typedef struct {
    const char *键;
    主题项类型 类型;
    size_t     偏移;      /* offsetof(Theme, 字段) */
    size_t     大小;      /* 字段字节数，抄/设颜色 的 n */
    const char *默认值;   /* 只有颜色用，其余写 NULL */
    int        下限;      /* 只有数字用，其余写 0 */
    int        上限;
} 主题项;

static const 主题项 主题项表[] = {
    { "用户色", 主题项_颜色, offsetof(Theme, 用户), sizeof(((Theme *)0)->用户), "36", 0, 0 },
    { "AI色", 主题项_颜色, offsetof(Theme, AI), sizeof(((Theme *)0)->AI), "32", 0, 0 },
    { "工具色", 主题项_颜色, offsetof(Theme, 工具), sizeof(((Theme *)0)->工具), "33", 0, 0 },
    { "系统色", 主题项_颜色, offsetof(Theme, 系统), sizeof(((Theme *)0)->系统), "90", 0, 0 },
    { "思考色", 主题项_颜色, offsetof(Theme, 思考), sizeof(((Theme *)0)->思考), "90", 0, 0 },
    { "横线色", 主题项_颜色, offsetof(Theme, 横线), sizeof(((Theme *)0)->横线), "90", 0, 0 },
    { "状态栏", 主题项_颜色, offsetof(Theme, 状态栏), sizeof(((Theme *)0)->状态栏), "1;97;48;5;236", 0, 0 },
    { "指标栏", 主题项_颜色, offsetof(Theme, 指标栏), sizeof(((Theme *)0)->指标栏), "90;48;5;236", 0, 0 },
    { "强调色", 主题项_颜色, offsetof(Theme, 强调), sizeof(((Theme *)0)->强调), "96", 0, 0 },
    { "输入色", 主题项_颜色, offsetof(Theme, 输入), sizeof(((Theme *)0)->输入), "96", 0, 0 },
    { "分隔线开关", 主题项_开关, offsetof(Theme, 分隔线开关), sizeof(((Theme *)0)->分隔线开关), NULL, 0, 0 },
    { "用户分隔", 主题项_文本, offsetof(Theme, 用户分隔), sizeof(((Theme *)0)->用户分隔), NULL, 0, 0 },
    { "AI分隔", 主题项_文本, offsetof(Theme, AI分隔), sizeof(((Theme *)0)->AI分隔), NULL, 0, 0 },
    { "分隔线字符", 主题项_文本, offsetof(Theme, 分隔线字符), sizeof(((Theme *)0)->分隔线字符), NULL, 0, 0 },
    { "分隔线宽度", 主题项_文本, offsetof(Theme, 分隔线宽度), sizeof(((Theme *)0)->分隔线宽度), NULL, 0, 0 },
    { "输入前缀", 主题项_文本, offsetof(Theme, 输入前缀), sizeof(((Theme *)0)->输入前缀), NULL, 0, 0 },
    { "输入提示", 主题项_文本, offsetof(Theme, 输入提示), sizeof(((Theme *)0)->输入提示), NULL, 0, 0 },
    { "插话提示", 主题项_文本, offsetof(Theme, 插话提示), sizeof(((Theme *)0)->插话提示), NULL, 0, 0 },
    { "就绪文案", 主题项_文本, offsetof(Theme, 就绪文案), sizeof(((Theme *)0)->就绪文案), NULL, 0, 0 },
    { "中断文案", 主题项_文本, offsetof(Theme, 中断文案), sizeof(((Theme *)0)->中断文案), NULL, 0, 0 },
    { "状态栏开关", 主题项_开关, offsetof(Theme, 状态栏开关), sizeof(((Theme *)0)->状态栏开关), NULL, 0, 0 },
    { "指标栏开关", 主题项_开关, offsetof(Theme, 指标栏开关), sizeof(((Theme *)0)->指标栏开关), NULL, 0, 0 },
    { "思考中文案", 主题项_文本, offsetof(Theme, 思考中), sizeof(((Theme *)0)->思考中), NULL, 0, 0 },
    { "思考完成文案", 主题项_文本, offsetof(Theme, 思考完成), sizeof(((Theme *)0)->思考完成), NULL, 0, 0 },
    { "指标栏显示", 主题项_文本, offsetof(Theme, 指标显示), sizeof(((Theme *)0)->指标显示), NULL, 0, 0 },
    { "面板标签输入", 主题项_文本, offsetof(Theme, 标签输入), sizeof(((Theme *)0)->标签输入), NULL, 0, 0 },
    { "面板标签状态", 主题项_文本, offsetof(Theme, 标签状态), sizeof(((Theme *)0)->标签状态), NULL, 0, 0 },
    { "面板标签指标", 主题项_文本, offsetof(Theme, 标签指标), sizeof(((Theme *)0)->标签指标), NULL, 0, 0 },
    { "状态栏格式", 主题项_文本, offsetof(Theme, 状态栏格式), sizeof(((Theme *)0)->状态栏格式), NULL, 0, 0 },
    { "命令排队文案", 主题项_文本, offsetof(Theme, 命令排队文案), sizeof(((Theme *)0)->命令排队文案), NULL, 0, 0 },
    { "面板左上", 主题项_文本, offsetof(Theme, 面板左上), sizeof(((Theme *)0)->面板左上), NULL, 0, 0 },
    { "面板右上", 主题项_文本, offsetof(Theme, 面板右上), sizeof(((Theme *)0)->面板右上), NULL, 0, 0 },
    { "面板左下", 主题项_文本, offsetof(Theme, 面板左下), sizeof(((Theme *)0)->面板左下), NULL, 0, 0 },
    { "面板右下", 主题项_文本, offsetof(Theme, 面板右下), sizeof(((Theme *)0)->面板右下), NULL, 0, 0 },
    { "面板横线", 主题项_文本, offsetof(Theme, 面板横线), sizeof(((Theme *)0)->面板横线), NULL, 0, 0 },
    { "面板竖线", 主题项_文本, offsetof(Theme, 面板竖线), sizeof(((Theme *)0)->面板竖线), NULL, 0, 0 },
    { "面板左中", 主题项_文本, offsetof(Theme, 面板左中), sizeof(((Theme *)0)->面板左中), NULL, 0, 0 },
    { "面板右中", 主题项_文本, offsetof(Theme, 面板右中), sizeof(((Theme *)0)->面板右中), NULL, 0, 0 },
    { "消息间隔行", 主题项_开关, offsetof(Theme, 消息间隔行), sizeof(((Theme *)0)->消息间隔行), NULL, 0, 0 },
    { "剥markdown", 主题项_开关, offsetof(Theme, 剥markdown), sizeof(((Theme *)0)->剥markdown), NULL, 0, 0 },
    { "窄屏收缩顺序", 主题项_文本, offsetof(Theme, 窄屏收缩顺序), sizeof(((Theme *)0)->窄屏收缩顺序), NULL, 0, 0 },
    { "输入竖线", 主题项_开关, offsetof(Theme, 输入竖线), sizeof(((Theme *)0)->输入竖线), NULL, 0, 0 },
    { "输入上边框", 主题项_开关, offsetof(Theme, 输入上边框), sizeof(((Theme *)0)->输入上边框), NULL, 0, 0 },
    { "输入下边框", 主题项_开关, offsetof(Theme, 输入下边框), sizeof(((Theme *)0)->输入下边框), NULL, 0, 0 },
    /* 数字项：前 5 列同上，后两列是夹取的上下限 */
    { "左边距",   主题项_数字, offsetof(Theme, 左边距),   sizeof(((Theme *)0)->左边距),   NULL, 0, 8 },
    { "右边距",   主题项_数字, offsetof(Theme, 右边距),   sizeof(((Theme *)0)->右边距),   NULL, 0, 8 },
    { "会话条数", 主题项_数字, offsetof(Theme, 会话条数), sizeof(((Theme *)0)->会话条数), NULL, 1, 会话上限 },
};

/* 开关字段按 int 读写，类型必须真是 int —— 类型错了在这里就编译不过。
   表里每加一行「主题项_开关」，就要在这里补一行断言。 */
_Static_assert(sizeof(((Theme *)0)->分隔线开关) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->状态栏开关) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->指标栏开关) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->消息间隔行) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->剥markdown) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->输入竖线)   == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->输入上边框) == sizeof(int), "开关字段必须是 int");
_Static_assert(sizeof(((Theme *)0)->输入下边框) == sizeof(int), "开关字段必须是 int");

/* 表里查到的简单项：颜色 / 文本 / 开关 / 数字。查到返回 1，没查到返回 0 */
static int 解析主题行(TUI *t, const char *k, const char *v) {
    for (size_t i = 0; i < sizeof(主题项表) / sizeof(主题项表[0]); i++) {
        const 主题项 *项 = &主题项表[i];
        if (strcmp(k, 项->键)) continue;
        char *字段 = (char *)&t->theme + 项->偏移;
        switch (项->类型) {
        case 主题项_颜色: 设颜色(字段, 项->大小, k, v, 项->默认值); break;
        case 主题项_文本: 抄(字段, 项->大小, v); break;
        case 主题项_开关: *(int *)字段 = config_parse_bool(v, *(int *)字段); break;
        case 主题项_数字: {
            int n = atoi(v);
            if (n < 项->下限) n = 项->下限;
            if (n > 项->上限) n = 项->上限;
            *(int *)字段 = n;
            break;
        }
        }
        return 1;
    }
    return 0;
}

/* 表里放不下的那些：枚举、带范围的数字、多字段联动。逻辑与改前一字不差 */
static void 解析主题数值(TUI *t, const char *k, const char *v) {
        if (!strcmp(k, "思考显示")) {
            if (!strcmp(v, "状态行")) t->theme.思考显示 = 思考状态行;
            else if (!strcmp(v, "关闭")) t->theme.思考显示 = 思考关闭;
            else t->theme.思考显示 = 思考滚动正文;
        }
        else if (!strcmp(k, "数字单位")) {
            if (!strcmp(v, "auto") || !strcmp(v, "K") || !strcmp(v, "M"))
                抄(t->theme.数字单位, sizeof(t->theme.数字单位), v);
            else log_debug("界面.txt 数字单位只支持 auto/K/M，已用默认");
        }
        else if (!strcmp(k, "续行缩进")) {
            if (!strcmp(v, "前缀") || !strcmp(v, "prefix")) t->theme.续行缩进模式 = 1;
            else if (!strcmp(v, "顶格") || !strcmp(v, "none") || !strcmp(v, "0")) t->theme.续行缩进模式 = 0;
            else {
                int n = atoi(v);
                if (n < 0) n = 0;
                if (n > 8) n = 8;
                t->theme.续行缩进模式 = 2;
                t->theme.续行缩进列 = n;
            }
        }
        else if (!strcmp(k, "输入边框")) {
            /* 快捷方式，等价于同时设三个开关；写在三个开关后面会覆盖它们 */
            if (!strcmp(v, "none")) {
                t->theme.输入竖线 = 0; t->theme.输入上边框 = 0; t->theme.输入下边框 = 0;
            } else if (!strcmp(v, "rule")) {
                t->theme.输入竖线 = 0; t->theme.输入上边框 = 0; t->theme.输入下边框 = 1;
            } else if (!strcmp(v, "box") || !strcmp(v, "round") || !strcmp(v, "double")) {
                t->theme.输入竖线 = 1; t->theme.输入上边框 = 1; t->theme.输入下边框 = 1;
            } else if (!strcmp(v, "auto")) {
                /* 跟随面板，不改 */
            } else {
                log_debug("界面.txt 输入边框只支持 auto/box/round/double/rule/none");
            }
        }
}

static void 载入主题(TUI *t) {
    主题默认(&t->theme);

    char dir[MAX_PATH_LEN];
    config_dir(t->cfg, dir, sizeof(dir));
    char *path = path_join(dir, "界面.txt");
    char *content = read_file(path, NULL);
    free(path);
    if (!content) return;

    char *save = NULL;
    for (char *line = strtok_r(content, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *s2 = str_trim_inplace(line);
        if (*s2 == '\0' || *s2 == '#') continue;
        char *eq = strchr(s2, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = str_trim_inplace(s2);
        char *v = str_trim_inplace(eq + 1);
        if (!*v) continue;
        /* 去掉行尾注释（# 到行末），但保留文字中间的空格，比如分隔线模板 */
        char *井 = strchr(v, '#');
        if (井) *井 = '\0';
        v = str_trim_inplace(v);
        if (!*v) continue;

        if (!解析主题行(t, k, v)) 解析主题数值(t, k, v);
    }
    free(content);
}

/* ============================================================
 * 绘制
 * ============================================================ */

/* 画一行对话：左右留出「左边距/右边距」，并把整行剩余部分清空 */
static void 画对话行(TUI *t, int row, const char *text, int color) {
    int 左 = t->theme.左边距;
    int 右 = t->theme.右边距;
    int 宽 = t->cols - 左 - 右;
    if (宽 < 10) { 左 = 0; 右 = 0; 宽 = t->cols; }
    if (左 < 0) 左 = 0;
    if (左 > t->cols - 1) 左 = t->cols - 1;

    term_goto(row, 0);
    for (int i = 0; i < 左; i++) putchar(' ');

    char buf[4096];
    term_fit(text ? text : "", 宽, buf, sizeof(buf));
    printf("%s%s%s", 颜色(t, color), buf, t->theme.重置);

    for (int i = 左 + 宽; i < t->cols; i++) putchar(' ');
}

static void 画对话区(TUI *t) {
    /* 等待提示只占正文区末尾一行，回复或工具开始后随重绘消失。 */
    int 显示等待 = t->busy && !t->tool_running && t->scroll == 0 &&
        t->theme.思考显示 != 思考关闭 &&
        (!t->首字已到 || (t->thinking_on && t->theme.思考显示 == 思考状态行));
    int 总 = t->line_count + 显示等待;
    int 可见 = t->chat_h;
    int 起 = 总 - 可见 - t->scroll;
    if (起 < 0) 起 = 0;

    /* 内容不足一屏时贴着输入框往上排，别留一大片空白在中间 */
    int 空行 = 可见 - 总;
    if (空行 < 0) 空行 = 0;

    for (int i = 0; i < 可见; i++) {
        int idx = i - 空行 + 起;
        if (显示等待 && idx == t->line_count) {
            char 文案[64];
            double 已等 = 现在秒2() - t->请求开始;
            snprintf(文案, sizeof(文案), "%s… %ds", t->theme.思考中, (int)已等);
            画对话行(t, t->chat_top + i, 文案, COL_THINK);
        } else if (idx >= 0 && idx < t->line_count) {
            画对话行(t, t->chat_top + i, t->lines[idx].text, t->lines[idx].color);
        } else {
            画对话行(t, t->chat_top + i, "", COL_DEFAULT);
        }
    }
}

/* 在对话视图和数据视图之间切换 */
static void 切换视图(TUI *t) {
    t->看日志 = !t->看日志;
    t->日志滚动 = 0;          /* 每次进入都停在最新位置 */
    snprintf(t->state, sizeof(t->state), t->看日志 ? "数据视图 · Tab 返回" : "就绪");
    重绘(t);
}

/* Reserve space before appending, including when a single fragment is huge. */
static int append_tail(StrBuf *b, const char *s, size_t n, size_t limit) {
    int cut = n > limit || b->len > limit - n;
    if (n >= limit) {
        s += n - limit;
        n = limit;
        if (cut) while (n && ((unsigned char)*s & 0xc0) == 0x80) { s++; n--; }
        sb_clear(b);
    } else if (cut) {
        size_t keep = (limit - n) / 2;
        const char *start = utf8_tail(b->data, keep);
        keep = b->len - (size_t)(start - b->data);
        memmove(b->data, start, keep);
        b->len = keep;
        b->data[keep] = '\0';
    }
    sb_append_len(b, s, n);
    return cut;
}

static void 日志片段(TUI *t, const char *s, size_t n) {
    if (n && append_tail(&t->日志, s, n, LOG_BYTES)) {
        t->日志折宽 = 0; /* 裁掉前缀，行索引需重新定位 */
        t->日志已裁 = 1;
    }
}

/* 在输入端过滤控制序列，跨分片保留 CSI、OSC 状态。 */
static void 日志加(TUI *t, const char *s) {
    enum { plain, escape, csi, osc, osc_escape };
    if (!s) return;
    const char *start = s;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (t->日志转义 == plain && ((c >= 0x20 && c != 0x7f) || c == '\n')) continue;
        日志片段(t, start, (size_t)(s - start));
        start = s + 1;
        switch (t->日志转义) {
        case escape: t->日志转义 = c == '[' ? csi : c == ']' ? osc : plain; break;
        case csi: if (c >= 0x40 && c <= 0x7e) t->日志转义 = plain; break;
        case osc: case osc_escape:
            if (c == '\a' || (t->日志转义 == osc_escape && c == '\\')) t->日志转义 = plain;
            else t->日志转义 = c == 0x1b ? osc_escape : osc;
            break;
        default:
            if (c == 0x1b) t->日志转义 = escape;
            else if (c == '\t') 日志片段(t, " ", 1);
        }
    }
    日志片段(t, start, (size_t)(s - start));
}

static void 更新日志行(TUI *t) {
    int width = t->cols - 2;
    if (width < 1) width = 1;
    if (t->日志折宽 != width) {
        t->日志折宽 = width;
        t->日志行首 = t->日志行数 = t->日志尾宽 = 0;
        t->日志已分行 = 0;
        t->日志新行 = 1;
    }
    while (t->日志已分行 < t->日志.len) {
        size_t pos = t->日志已分行;
        const unsigned char *p = (const unsigned char *)t->日志.data + pos;
        int n = utf8_next(p);
        if (n == 1 && (size_t)utf8_char_len(*p) > t->日志.len - pos) {
            size_t j = pos + 1;
            while (j < t->日志.len && ((unsigned char)t->日志.data[j] & 0xc0) == 0x80) j++;
            if (j == t->日志.len) break; /* 下个片段可能补全这个字符 */
        }
        int cw = *p == '\n' ? 0 : 字符宽((const char *)p, n);
        if (t->日志新行 || t->日志尾宽 + cw > width) {
            if (t->日志行数 == LOG_ROWS) {
                t->日志行首 = (t->日志行首 + 1) % LOG_ROWS;
                t->日志行数--;
            }
            int tail = (t->日志行首 + t->日志行数++) % LOG_ROWS;
            t->日志行[tail] = (LogRow){pos, 0};
            t->日志尾宽 = 0;
        }
        t->日志新行 = *p == '\n';
        if (!t->日志新行) {
            int tail = (t->日志行首 + t->日志行数 - 1) % LOG_ROWS;
            t->日志行[tail].length += (size_t)n;
            t->日志尾宽 += cw;
        }
        t->日志已分行 += (size_t)n;
    }
    if (t->日志滚动 > t->日志行数) t->日志滚动 = t->日志行数;
}

/*
 * 9.1.30：会话标题进终端前洗一遍 ESC/CSI/OSC 和 C0 控制符
 * —— 跟 加折行 / 日志加 用的是同一套规则，避免别人写进标题的转义序列花屏。
 */
static char *洗标题(const char *s) {
    StrBuf sb;
    sb_init(&sb);
    const char *p = s ? s : "";
    while (*p) {
        unsigned char c = (unsigned char)*p;
        if (c == 0x1b) {
            p++;
            if (*p == '[') {
                p++;
                while (*p && !((unsigned char)*p >= 0x40 && (unsigned char)*p <= 0x7e)) p++;
                if (*p) p++;
            } else if (*p == ']') {
                p++;
                while (*p && *p != '\a' && !(*p == 0x1b && p[1] == '\\')) p++;
                if (*p == '\a') p++;
                else if (*p == 0x1b && p[1] == '\\') p += 2;
            } else if (*p) {
                p++;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7f) { p++; continue; }
        sb_append_char(&sb, (char)c);
        p++;
    }
    return sb_take(&sb);
}

static void 画会话选择(TUI *t) {
    int 可见 = t->chat_h;
    int 用 = t->会话条数 + 2;
    int 起 = 0;
    if (用 > 可见) 起 = t->会话选中 - 可见 + 3;
    if (起 < 0) 起 = 0;
    if (起 > t->会话条数 - 1) 起 = t->会话条数 > 0 ? t->会话条数 - 1 : 0;

    for (int i = 0; i < 可见; i++) {
        term_goto(t->chat_top + i, 0);
        char 行[1024];
        int idx = 起 + i - 2;      /* 前两行是标题和分隔线 */

        if (i == 0) {
            snprintf(行, sizeof(行), "  历史会话 · ↑↓ 选择 · Enter 打开 · d 删除 · Esc 取消");
        } else if (i == 1) {
            snprintf(行, sizeof(行), "  ─────────────────────────────────────────────");
        } else if (idx >= 0 && idx < t->会话条数) {
            const char *选中 = (idx == t->会话选中) ? "▶ " : "  ";
            char *净题 = 洗标题(t->会话题[idx]);
            if (!净题) 净题 = str_dup("");
            char *短题 = utf8_truncate_dup(净题, 40);
            free(净题);
            snprintf(行, sizeof(行), " %s%2d. [%s] %s", 选中, idx + 1,
                     t->会话时[idx][0] ? t->会话时[idx] + 11 : "??", 短题);
            free(短题);
        } else {
            snprintf(行, sizeof(行), "  ");
        }

        char fitted[4096];
        term_fit(行, t->cols, fitted, sizeof(fitted));
        const char *col = (idx >= 0 && idx == t->会话选中) ? t->theme.强调 : t->theme.系统;
        printf("%s%s%s", col, fitted, t->theme.重置);
    }
}

static void 画日志(TUI *t) {
    更新日志行(t);
    int header = t->chat_h > 1 && (t->日志已裁 || (t->日志行数 && t->日志行[t->日志行首].start));
    if (header) 画对话行(t, t->chat_top, "数据视图 · 仅保留最近日志", COL_DIM);
    int top = t->chat_top + header;
    int 可见 = t->chat_h - header;
    int 起 = t->日志行数 - 可见 - t->日志滚动;
    if (起 < 0) 起 = 0;
    if (起 > t->日志行数) 起 = t->日志行数;

    int 空行 = 可见 - t->日志行数;
    if (空行 < 0) 空行 = 0;

    for (int i = 0; i < 可见; i++) {
        int idx = i - 空行 + 起;
        if (idx >= 0 && idx < t->日志行数) {
            LogRow row = t->日志行[(t->日志行首 + idx) % LOG_ROWS];
            char *text = t->日志.data + row.start;
            char end = text[row.length];
            text[row.length] = '\0';
            画对话行(t, top + i, text, COL_SYS);
            text[row.length] = end;
        } else {
            画对话行(t, top + i, "", COL_DEFAULT);
        }
    }
}

static void 画状态行(TUI *t) {
    char 行[2][512];
    int n = 排状态(t, 行);
    int 框 = t->有面板 && t->有竖线;

    for (int i = 0; i < n; i++) {
        画竖边(t, t->status_row + i);
        term_goto(t->status_row + i, 框 ? 1 : 0);
        char fitted[4096];
        term_fit(行[i], 框 ? t->cols - 2 : t->cols, fitted, sizeof(fitted));
        printf("%s%s%s", t->theme.状态栏, fitted, t->theme.重置);
    }
}

/* 一个字符在终端占几列（跟 term_fit / display_width 同一套规则） */
static int 单字宽(const unsigned char *p, int n) {
    if (n <= 2) return 1;
    unsigned cp = 0;
    if (n == 3) cp = ((unsigned)p[0] & 0x0F) << 12 | ((unsigned)p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    else cp = ((unsigned)p[0] & 0x07) << 18 | ((unsigned)p[1] & 0x3F) << 12 |
              ((unsigned)p[2] & 0x3F) << 6 | (p[3] & 0x3F);
    if (cp >= 0x2500 && cp <= 0x25FF) return 1;
    return 2;
}

/* s 的前 n 个字节占几列 */
static int 段宽(const char *s, int n) {
    int w = 0;
    const unsigned char *p = (const unsigned char *)s;
    const unsigned char *e = p + n;
    while (p < e && *p) {
        int k = utf8_next(p);
        if (p + k > e) break;
        w += 单字宽(p, k);
        p += k;
    }
    return w;
}

/* 9.1.6：删掉光标前那个字符（退格），光标跟着往回挪 */
static void 删光标前一字符(TUI *t) {
    if (t->input_pos < 0) t->input_pos = 0;
    if (t->input_pos > t->input_len) t->input_pos = t->input_len;
    if (t->input_pos == 0) return;
    int 前 = 前一字符起(t, t->input_pos);
    int 尾 = t->input_len - t->input_pos;
    memmove(t->input + 前, t->input + t->input_pos, (size_t)尾 + 1);
    t->input_len -= t->input_pos - 前;
    t->input_pos = 前;
}

/* 从 pos 往前退，直到宽度不超过 maxw；返回新的起点字节偏移（用于输入框横向滚动） */
static int 回退到宽(const char *s, int pos, int maxw) {
    int 列 = 0, i = pos;
    while (i > 0) {
        int j = i - 1;
        while (j > 0 && ((unsigned char)s[j] & 0xC0) == 0x80) j--;
        int k = utf8_next((const unsigned char *)s + j);
        if (j + k > i) k = i - j;
        int w = 单字宽((const unsigned char *)s + j, k);
        if (列 + w > maxw) break;
        列 += w;
        i = j;
    }
    return i;
}

static void 画输入框(TUI *t) {
    char 提示缓冲[32];
    snprintf(提示缓冲, sizeof(提示缓冲), "%s", t->busy ? t->theme.插话提示 : t->theme.输入前缀);
    size_t 提长 = strlen(提示缓冲);
    if (提长 > 0 && 提示缓冲[提长 - 1] != ' ' && 提长 + 1 < sizeof(提示缓冲)) {
        提示缓冲[提长] = ' ';
        提示缓冲[提长 + 1] = '\0';
    }
    const char *提示 = 提示缓冲;
    int 左 = (t->有面板 && t->有竖线 && t->theme.输入竖线) ? 1 : 0;

    画竖边(t, t->input_row);
    term_goto(t->input_row, 左);
    printf("%s%s%s", t->theme.输入, 提示, t->theme.重置);

    int 宽 = t->cols - 左 - (左 ? 1 : 0) - display_width(提示);
    if (宽 < 1) 宽 = 1;
    char fitted[8192];

    int 光标列 = 0;
    if (t->input_len == 0) {
        /* 空输入时显示占位提示，用户一打字就被真实内容覆盖 */
        term_fit(t->theme.输入提示, 宽, fitted, sizeof(fitted));
        printf("%s%s%s", t->theme.系统, fitted, t->theme.重置);
    } else {
        /* 9.1.6：按光标位置横向滚动，光标那一格反显 */
        if (t->input_pos < 0) t->input_pos = 0;
        if (t->input_pos > t->input_len) t->input_pos = t->input_len;
        int 起 = 回退到宽(t->input, t->input_pos, 宽 > 1 ? 宽 - 1 : 0);
        int 列 = 0, i = 起, 画过光标 = 0;
        while (列 < 宽) {
            if (!画过光标 && i == t->input_pos) {
                if (i < t->input_len) {
                    const unsigned char *cp = (const unsigned char *)t->input + i;
                    int k = utf8_next(cp);
                    if (i + k > t->input_len) k = t->input_len - i;
                    int w = 单字宽(cp, k);
                    if (列 + w > 宽) break;
                    printf("%s%.*s%s", t->theme.强调, k, (const char *)cp, t->theme.重置);
                    列 += w; i += k;
                } else {
                    printf("%s %s", t->theme.强调, t->theme.重置);
                    列 += 1;
                }
                画过光标 = 1;
                continue;
            }
            if (i >= t->input_len) { putchar(' '); 列++; continue; }
            const unsigned char *cp = (const unsigned char *)t->input + i;
            int k = utf8_next(cp);
            if (i + k > t->input_len) k = t->input_len - i;
            int w = 单字宽(cp, k);
            if (列 + w > 宽) break;
            fwrite(cp, 1, (size_t)k, stdout);
            列 += w; i += k;
        }
        光标列 = 段宽(t->input + 起, t->input_pos - 起);
    }

    if (光标列 > 宽) 光标列 = 宽;
    term_goto(t->input_row, 左 + display_width(提示) + 光标列);
}

/* 只重画输入框这一行：打字时用它，省掉整屏重绘的卡顿 */
static void 重绘输入(TUI *t) {
    画输入框(t);
    fflush(stdout);
}

static void 画指标栏(TUI *t) {
    指标行组 rows;
    int n = 排指标(t, &rows, t->metric_h);
    int 框 = t->有面板 && t->有竖线;

    for (int i = 0; i < n && i < t->metric_h; i++) {
        画竖边(t, t->metric_top + i);
        term_goto(t->metric_top + i, 框 ? 1 : 0);
        char fitted[4096];
        term_fit(rows.行[i], 框 ? t->cols - 2 : t->cols, fitted, sizeof(fitted));
        printf("%s%s%s", t->theme.指标栏, fitted, t->theme.重置);
    }
}

/* 固定确认页。详情按字节偏移翻页，换行和屏宽都参与分页。 */
static size_t 画确认文字(int row, const char *s, int width) {
    char line[4096];
    size_t len = 0, consumed = 0;
    int cols = 0;
    while (*s && *s != '\n' && len + 4 < sizeof(line)) {
        unsigned char c = (unsigned char)*s;
        int n = utf8_next((const unsigned char *)s);
        int w = 字符宽(s, n);
        if (cols + w > width) break;
        if (c < 0x20 || c == 0x7f || (c >= 0x80 && n == 1) ||
            (c == 0xc2 && n == 2 && (unsigned char)s[1] < 0xa0)) {
            line[len++] = '?';
        } else {
            memcpy(line + len, s, (size_t)n);
            len += (size_t)n;
        }
        cols += w;
        s += n;
        consumed += (size_t)n;
    }
    line[len] = '\0';
    term_puts_at(row, 0, width, line);
    return consumed + (*s == '\n');
}

static void 画确认(TUI *t) {
    int rows, width;
    term_size(&rows, &width);
    int usable = rows >= 3 && width >= 10;
    t->确认可允许 = 0;
    if (!usable) {
        term_puts_at(0, 0, width, "扩大窗口");
        t->确认下一页 = t->确认偏移;
    } else {
        画确认文字(0, t->确认名称, width);
        size_t next = t->确认偏移;
        for (int row = 1; row < rows - 1; row++)
            next += 画确认文字(row, t->确认详情 + next, width);
        t->确认下一页 = next;
        t->确认可允许 = !t->确认详情[next];
        term_puts_at(rows - 1, 0, width, t->确认详情[next] ? "空格翻页 · n 取消" : "y 允许 · n 取消");
    }
    fflush(stdout);
}

static void 重绘(TUI *t) {
    if (t->确认详情) { 画确认(t); return; }
    算布局(t);

    if (t->选会话) 画会话选择(t);
    else if (t->看日志) 画日志(t);
    else 画对话区(t);
    if (t->队列提示) 画对话行(t, t->chat_top, t->队列提示, COL_TOOL);

    画输入框(t);
    if (t->theme.状态栏开关) 画状态行(t);
    if (t->theme.指标栏开关) 画指标栏(t);

    /* 面板框线最后画，压在内容之上，边界干净 */
    if (t->有面板) {
        if (t->theme.输入上边框)
            画横线(t, t->panel_top, t->框tl, t->框tr, t->有标签 ? t->theme.标签输入 : NULL);
        if (t->theme.输入下边框)
            画横线(t, t->panel_sep1, t->框ml, t->框mr, t->有标签 ? t->theme.标签状态 : NULL);
        if (t->panel_sep2 >= 0)
            画横线(t, t->panel_sep2, t->框ml, t->框mr, t->theme.标签指标);
        画横线(t, t->panel_bottom, t->框bl, t->框br, NULL);
    }
    fflush(stdout);
}

/* ============================================================
 * 回调
 * ============================================================ */

/*
 * 消息分隔：你发言前、以及每条回复开头，压一条横线。
 * 连着的工具行/思考行不再重复压，免得满屏都是线。
 */
static void 消息分隔(TUI *t, const char *who) {
    int 是用户 = !strcmp(who, "你");

    if (!t->theme.分隔线开关) {
        snprintf(t->上一消息作者, sizeof(t->上一消息作者), "%s", who);
        return;
    }

    int 是回复开头 = !strcmp(who, "AI") &&
                     (!t->上一消息作者[0] || !strcmp(t->上一消息作者, "你"));
    if (!是用户 && !是回复开头) {
        snprintf(t->上一消息作者, sizeof(t->上一消息作者), "%s", who);
        return;
    }

    int 宽 = t->cols - 2;
    if (!strcmp(t->theme.分隔线宽度, "full") || !t->theme.分隔线宽度[0]) {
        宽 = t->cols - 2;
    } else {
        宽 = atoi(t->theme.分隔线宽度);
        if (宽 < 1) 宽 = t->cols - 2;
    }
    if (宽 < 4) 宽 = 4;

    const char *模板 = 是用户 ? t->theme.用户分隔 : t->theme.AI分隔;
    const char *字符 = t->theme.分隔线字符[0] ? t->theme.分隔线字符 : "─";
    int 字符宽 = display_width(字符);
    if (字符宽 < 1) 字符宽 = 1;

    if (t->theme.消息间隔行 && t->line_count > 0) {
        if (t->line_count > 0 && t->lines[t->line_count - 1].text[0] != '\0')
            加一行(t, "", COL_DEFAULT);
    }

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, 模板);
    int 已有 = display_width(sb.data);
    for (int i = 已有; i < 宽; i += 字符宽) sb_append(&sb, 字符);

    加一行(t, sb.data, 是用户 ? COL_USER : COL_DIM);
    sb_free(&sb);

    snprintf(t->上一消息作者, sizeof(t->上一消息作者), "%s", who);
}

void ui_on_text(const char *who, const char *text, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t || !who || !text) return;

    /*
     * 防重复渲染：同一条内容在 3 秒内被回调两次，直接忽略。
     * 正常路径不会这样；这是给流式收尾/状态消息交错时兜底，
     * 避免用户看到整段回复叠两遍。
     */
    unsigned long long h = 1469598103934665603ULL;
    for (const char *p = who ? who : ""; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    for (const char *p = text ? text : ""; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    double 现在 = 现在秒2();
    if (h == t->上次正文哈希 && !strcmp(who ? who : "", t->上次正文作者) &&
        现在 - t->上次正文时间 < 3.0) {
        return;
    }
    t->上次正文哈希 = h;
    t->上次正文时间 = 现在;
    snprintf(t->上次正文作者, sizeof(t->上次正文作者), "%s", who ? who : "");

    折叠思考(t);

    if (t->live_on) {
        /*
         * 流式显示时可能因为节流漏掉最后一小段，所以收尾时
         * 一律按完整正文重建一次，保证屏上和实际内容一致。
         */
        删到行(t, t->live_start);
        t->live_on = 0;
        sb_clear(&t->live);
    }

    int color = COL_DEFAULT;
    if (!strcmp(who, "你")) color = COL_USER;
    else if (!strcmp(who, "AI")) color = COL_AI;
    else if (!strcmp(who, "工具")) color = COL_TOOL;
    else if (!strcmp(who, "系统")) color = COL_SYS;

    消息分隔(t, who);

    char prefix[64];
    snprintf(prefix, sizeof(prefix), "%s: ", who);

    /* 屏幕上按开关剥掉 markdown 记号，日志里仍写原文 */
    StrBuf 净;
    sb_init(&净);
    const char *显示文 = text;
    if (t->theme.剥markdown) {
        剥markdown(text, &净);
        if (净.data && 净.len) 显示文 = 净.data;
    }
    if (color == COL_TOOL) 加折行(t, "", 显示文, color);
    else 加折行(t, prefix, 显示文, color);
    sb_free(&净);

    日志加(t, "\n");
    日志加(t, who);
    日志加(t, "：");
    日志加(t, text);
    日志加(t, "\n");

    重绘(t);
}

/* 把一条插话放进队列；同时立刻显示在对话区，让用户知道已经收下 */
static void 提交插话(TUI *t, char *文字) {
    if (!文字 || !*文字) return;

    double 现在 = 现在秒2();
    int 合并 = t->排队数 > 0 && t->上次插话时间 > 0 && 现在 - t->上次插话时间 < 3.0;
    if (合并) {
        /* 语音/输入法常把一句话分成几段、每段补一个回车：并进上一条 */
        size_t 旧长 = strlen(t->排队[t->排队数 - 1]);
        size_t 新长 = strlen(文字);
        char *合 = realloc(t->排队[t->排队数 - 1], 旧长 + 新长 + 2);
        if (合) {
            /* realloc 之后旧块已释放，判空格要看新块 合，不能再看 t->排队[...] */
            int 用空格 = 旧长 > 0 && 文字[0] != ' ' && 合[旧长 - 1] != ' ';
            if (用空格) 合[旧长++] = ' ';
            memcpy(合 + 旧长, 文字, 新长 + 1);
            t->排队[t->排队数 - 1] = 合;
            t->上次插话时间 = 现在;
            free(文字);
            char buf[2100];
            snprintf(buf, sizeof(buf), "你（插话 · 已合并）：%s", 合);
            加折行(t, "", buf, COL_USER);
            return;
        }
    }

    t->排队[t->排队数++] = 文字;
    t->上次插话时间 = 现在;

    char buf[2100];
    snprintf(buf, sizeof(buf), "你（插话 · 已排队 %d）：%s", t->排队数, 文字);
    加折行(t, "", buf, COL_USER);
    日志加(t, "\n──── 你（插话）────\n");
    日志加(t, 文字);
    日志加(t, "\n");
}

/* 忙碌路径的粘贴：整段当正文塞进输入框，里面的回车绝不当发送 */
static void 忙碌粘贴(TUI *t) {
    if (!t) return;
    for (;;) {
        unsigned char c = 0;
        ssize_t r;
        do { r = read(STDIN_FILENO, &c, 1); } while (r < 0 && errno == EINTR);
        if (r <= 0) break;

        if (c == 0x1b) {
            unsigned char tail[5];
            int m = 0;
            while (m < 5) {
                fd_set fds;
                struct timeval tv = {0, 20000};
                FD_ZERO(&fds);
                FD_SET(STDIN_FILENO, &fds);
                if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) break;
                if (read(STDIN_FILENO, &tail[m], 1) != 1) break;
                m++;
            }
            if (m == 5 && tail[0] == '[' && !strncmp((char *)tail + 1, "201~", 4)) break;
            ui_feed_key(' ');
            continue;
        }
        if (c == '\r' || c == '\n') { ui_feed_key('\n'); continue; }
        if (c == '\t') { ui_feed_key(' '); continue; }
        if (c < 0x20) continue;
        ui_feed_key(c);
        if (t->input_len >= (int)sizeof(t->input) - 2) break;
    }
    if (t->待发至 > 0) t->待发至 = 现在秒2() + 1.0;
    重绘(t);
}

int ui_key_during_request(void) {
    unsigned char k = 0;
    if (read(STDIN_FILENO, &k, 1) != 1) return 1;

    if (k == 0x03) return 0;          /* Ctrl+C */

    /* 忙碌时粘贴：ESC[200~ … ESC[201~ 整段当正文 */
    if (k == 0x1b) {
        unsigned char seq[8];
        int m = 0;
        while (m < (int)sizeof(seq) - 1) {
            fd_set fds;
            struct timeval tv = {0, 30000};
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) break;
            if (read(STDIN_FILENO, &seq[m], 1) != 1) break;
            m++;
            unsigned char last = seq[m - 1];
            if (last == '~') break;
            if (m >= 2 && last >= 'A' && last <= 'Z') break;
            if (m == 1 && last != '[') break;
        }
        if (m == 4 && seq[0] == '[' && !strncmp((char *)seq + 1, "200~", 4)) {
            忙碌粘贴(g_tui);
            return 1;
        }
        if (m == 0) return 0;          /* 单独 ESC：中断 */
        return 1;                      /* 方向键等：忽略 */
    }

    if (k == '\t') {                  /* 思考/执行中也能切数据视图 */
        if (g_tui) 切换视图(g_tui);
        return 1;
    }

    if (k == 0x1b) {
        /* 方向键/翻页键是 ESC 开头的一串，必须整串读掉；
           否则 ESC 被当成中断，后面的 [B 还会漏进输入框 */
        unsigned char seq[16];
        int m = 0;
        while (m < (int)sizeof(seq) - 1) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            struct timeval tv = {0, 30000};
            if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) break;
            if (read(STDIN_FILENO, &seq[m], 1) != 1) break;
            m++;
            unsigned char last = seq[m - 1];
            if (last == '~') break;
            if (m >= 2 && last >= 'A' && last <= 'Z') break;
            if (m == 1 && last != '[') break;
        }
        if (m == 0) return 0;          /* 真的是单独按 ESC：中断 */
        return 1;                      /* 方向键等：忽略，不当中断 */
    }

    if (g_ui_key) g_ui_key(k);
    return 1;
}

void ui_feed_key(unsigned char k) {
    TUI *t = g_tui;
    if (!t) return;

    /* 忙碌时输入的是插话：\n 也当回车提交（软键盘有时发 LF 不发 CR） */
    if (k == '\n') k = '\r';

    /*
     * 忙碌时的回车：先不立刻入队。
     * 语音/输入法/粘贴常在一段话中间补回车，立刻入队就会把一句话拆成
     * 好几条插话。这里压 1 秒：这 1 秒内还有输入就继续往后推，
     * 静下来才把整段当成一条插话入队（见「冲刷插话」）。
     */
    if (k == '\r') {
        if (t->input_len > 0) {
            /* 8.4.43：回车就是“这段说完了”。
               紧跟着还有字节 = 一整块粘贴/语音注入，
               回车只当正文换行；否则立刻整条入队，
               不再静默 1 秒去猜。 */
            if (紧接还有字节(40)) 追加输入(t, "\n", 1);
            else 冲刷插话(t);
        }
        return;
    }

    if (k == 0x7f || k == 0x08) {
        if (t->input_pos > 0) {
            删光标前一字符(t);
            重绘输入(t);
        }
        return;
    }

    /* 9.1.5：多字节字符先攒够再进输入框，半个汉字不入缓冲 */
    if (k >= 0x20) {
        char 一个[8] = {0};
        if (k < 0x80) {
            拼字复位();
            一个[0] = (char)k;
            一个[1] = '\0';
        } else {
            int m = 拼utf8(k, 一个);
            if (m <= 0) return;                 /* 还没凑齐，等后面的字节 */
        }
        if (t->input_len + (int)strlen(一个) < (int)sizeof(t->input) - 1) {
            /* 9.1.6：插在光标处 */
            if (t->input_pos < 0) t->input_pos = 0;
            if (t->input_pos > t->input_len) t->input_pos = t->input_len;
            size_t 长 = strlen(一个);
            int 尾 = t->input_len - t->input_pos;
            memmove(t->input + t->input_pos + 长, t->input + t->input_pos, (size_t)尾 + 1);
            memcpy(t->input + t->input_pos, 一个, 长);
            t->input_pos += (int)长;
            t->input_len += (int)strlen(一个);
            t->input[t->input_len] = '\0';
            if (t->待发至 > 0) t->待发至 = 现在秒2() + 1.0;   /* 还在写，继续等 */
            重绘输入(t);
        }
    }
}

/*
 * 把输入框里的内容作为「一条」插话入队。
 * 命令照旧走命令队列；插话队列满了就提示，不丢内容。
 */
static void 冲刷插话(TUI *t) {
    if (!t || t->input_len == 0) return;

    char *s = str_dup(t->input);
    if (!s) { t->队列提示 = "内存不足，输入已保留"; 重绘(t); return; }
    char *t2 = str_trim_inplace(s);
    int is_cmd = *t2 == '/' && commands_is_command(t2);

    if (is_cmd) {
        if (t->命令排队数 >= 4) { t->队列提示 = "命令队列已满，输入已保留"; free(s); 重绘(t); return; }
        if (strlen(t2) >= sizeof(t->命令排队[0])) { t->队列提示 = "命令过长，输入已保留"; free(s); 重绘(t); return; }
    } else if (*t2) {
        if (t->排队数 >= 8) { t->队列提示 = "插话队列已满，输入已保留"; free(s); 重绘(t); return; }
    }

    t->队列提示 = NULL;
    t->input[0] = '\0';
    t->input_len = 0;
    t->input_pos = 0;
    t->待发至 = 0;

    if (is_cmd) {
        snprintf(t->命令排队[t->命令排队数++], sizeof(t->命令排队[0]), "%s", t2);
        char 提示[600];
        const char *模板 = t->theme.命令排队文案;
        const char *位 = strstr(模板, "{命令}");
        if (位) {
            int 前 = (int)(位 - 模板);
            if (前 > (int)sizeof(提示) - 1) 前 = (int)sizeof(提示) - 1;
            snprintf(提示, sizeof(提示), "%.*s%s%s", 前, 模板, t2, 位 + sizeof("{命令}") - 1);
        } else {
            snprintf(提示, sizeof(提示), "%s%s", 模板, t2);
        }
        加折行(t, "", 提示, COL_SYS);
        日志加(t, "\n");
        日志加(t, 提示);
        日志加(t, "\n");
        free(s);
    } else if (*t2) {
        memmove(s, t2, strlen(t2) + 1);
        提交插话(t, s);
    } else {
        free(s);
    }
    重绘(t);
}

char *ui_take_interjection(void *ud) {
    TUI *t = 取TUI(ud);
    if (!t || ui_exit_signal) return NULL;

    /* 8.4.43：这里不再强行把没打完的半截话入队。
       用户还在写就等他按回车，模型先把当前轮回答完。 */

    if (t->排队数 == 0) return NULL;
    char *r = t->排队[0];
    memmove(t->排队, t->排队 + 1, sizeof(char *) * (size_t)(t->排队数 - 1));
    t->排队[--t->排队数] = NULL;
    return r;
}

void ui_on_content(const char *frag, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t || !frag) return;

    if (t->thinking_on) ui_on_thinking_done(t);  /* 回复一到，思考就收起来 */
    t->tool_running = 0;
    t->首字已到 = 1;
    snprintf(t->state, sizeof(t->state), "回复中");

    if (!t->live_on) {
        snprintf(t->上一消息作者, sizeof(t->上一消息作者), "你");  /* 强制压一条回复线 */
        消息分隔(t, "AI");
        t->live_on = 1;
        t->live_start = t->line_count;
        sb_clear(&t->live);
    }
    append_tail(&t->live, frag, strlen(frag), 300000);

    static double 上次 = 0;
    double now = 现在秒2();
    if (now - 上次 < 0.05) return;
    上次 = now;

    if (!t->看日志) {
        删到行(t, t->live_start);
        StrBuf 净;
        sb_init(&净);
        const char *流文 = t->live.data ? t->live.data : "";
        加折行(t, "AI: ", (t->theme.剥markdown && (剥markdown(流文, &净), 净.data)) ? 净.data : 流文, COL_AI);
        sb_free(&净);
    }
    重绘(t);
}

void ui_on_thinking(const char *frag, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t || !frag) return;

    t->tool_running = 0;
    t->thinking_on = 1;
    t->首字已到 = 1;

    日志加(t, frag);
    int 滚动 = t->theme.思考显示 == 思考滚动正文;
    if (滚动) append_tail(&t->思考显示, frag, strlen(frag), 2400);
    if (!滚动 && !t->看日志) return;

    static double 上次 = 0;
    double now = 现在秒2();
    if (now - 上次 < 0.05 && (!滚动 || t->思考块行数 > 0)) return;
    上次 = now;

    if (滚动) {
        移除思考行(t);
        t->思考起始行 = t->line_count;
        const char *可见 = utf8_tail(t->思考显示.data ? t->思考显示.data : "", 1200);
        加折行(t, "思考: ", 可见, COL_THINK);
        t->思考块行数 = t->line_count - t->思考起始行;
        t->scroll = 0;
    }
    重绘(t);
}

void ui_on_thinking_done(void *ud) {
    TUI *t = 取TUI(ud);
    if (!t) return;

    int 画过 = (t->思考起始行 >= 0 && t->思考块行数 > 0);
    double 秒 = t->请求开始 > 0 ? 现在秒2() - t->请求开始 : 0;
    折叠思考(t);

    /* 滚动正文模式下留一行“思考完成”，其余模式不留 */
    if (画过 && t->theme.思考显示 == 思考滚动正文) {
        char 文案[128];
        snprintf(文案, sizeof(文案), "%s", t->theme.思考完成);
        char *p = strstr(文案, "{秒}");
        if (p) {
            char 尾[96];
            snprintf(尾, sizeof(尾), "%s", p + sizeof("{秒}") - 1);
            snprintf(p, sizeof(文案) - (size_t)(p - 文案), "%.1f%s", 秒, 尾);
        }
        加折行(t, "", 文案, COL_SYS);
    }
    snprintf(t->state, sizeof(t->state), "回复/准备中");
}

void ui_on_tool(const char *name, const char *summary, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t) return;

    折叠思考(t);
    if (t->live_on) { t->live_on = 0; sb_clear(&t->live); }
    t->首字已到 = 1;

    t->tool_running = 1;
    t->tool_start = 现在秒2();
    t->tool_sec = 0;
    snprintf(t->state, sizeof(t->state), "执行中");

    char buf[1024];
    if (summary && *summary) snprintf(buf, sizeof(buf), "\n▶ %s  %s\n", name, summary);
    else snprintf(buf, sizeof(buf), "\n▶ %s\n", name);
    日志加(t, buf);

    if (t->看日志) t->日志滚动 = 0;
    重绘(t);
}

void ui_on_tool_result(const char *name, const char *result, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t || !result) return;
    (void)name;

    日志加(t, "  ↳ ");
    日志加(t, "工具输出\n");
    日志加(t, result);
    日志加(t, "\n");
    if (t->看日志) 重绘(t);
}

int ui_confirm(const char *name, const char *detail, void *ud) {
    TUI *t = 取TUI(ud);
    if (!t) return 0;

    if (ui_exit_signal) return 0;
    t->确认名称 = name ? name : "确认工具";
    t->确认详情 = detail && *detail ? detail : t->确认名称;
    t->确认偏移 = 0;
    snprintf(t->state, sizeof(t->state), "等待确认");
    tcflush(STDIN_FILENO, TCIFLUSH);
    重绘(t);

    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int ok = 0, 超时 = 0;
    while (!ui_exit_signal) {
        if (g_winch) { g_winch = 0; 重绘(t); }
        clock_gettime(CLOCK_MONOTONIC, &now);
        long left = 30000L - (now.tv_sec - start.tv_sec) * 1000L -
                    (now.tv_nsec - start.tv_nsec) / 1000000L;
        if (left <= 0) { 超时 = 1; break; }
        int r = wait_for_input(left > 200 ? 200 : (int)left);
        if (r < 0) { if (errno == EINTR) continue; break; }
        if (!r) continue;
        /* 9.1.30：poll 说有事可能只是 inbox/唤醒管道有数据，这时 read(stdin) 会卡死 */
        struct pollfd pf = {STDIN_FILENO, POLLIN, 0};
        if (poll(&pf, 1, 0) <= 0 || !(pf.revents & POLLIN)) continue;
        unsigned char k;
        if (read(STDIN_FILENO, &k, 1) != 1) break;
        if (k == ' ' && t->确认详情[t->确认下一页]) {
            t->确认偏移 = t->确认下一页;
            clock_gettime(CLOCK_MONOTONIC, &start);
            重绘(t);
            continue;
        }
        ok = t->确认可允许 && (k == 'y' || k == 'Y');
        break;
    }
    t->确认名称 = t->确认详情 = NULL;
    if (ui_exit_signal) { ui_tick(); return 0; }

    if (超时) {
        加折行(t, "", "  已取消（30 秒内没有确认）", COL_SYS);
        snprintf(t->state, sizeof(t->state), "思考中");
    } else {
        加折行(t, "", ok ? "  已允许" : "  已取消", COL_SYS);
        snprintf(t->state, sizeof(t->state), ok ? "执行中" : "思考中");
    }
    重绘(t);
    /* 超时返回 -1：让 core 能区分“超时跳过”和“用户明确拒绝” */
    if (超时) return -1;
    return ok;
}

/* ============================================================
 * 命令
 * ============================================================ */

static void 显示历史(TUI *t) {
    cJSON *list = memory_list_sessions(t->cfg);
    int n = cJSON_GetArraySize(list);
    if (n == 0) {
        加折行(t, "", "系统: 还没有历史会话", COL_SYS);
        cJSON_Delete(list);
        return;
    }

    t->会话条数 = n > t->theme.会话条数 ? t->theme.会话条数 : n;
    if (t->会话条数 > 会话上限) t->会话条数 = 会话上限;
    t->会话选中 = 0;
    for (int i = 0; i < t->会话条数; i++) {
        cJSON *it = cJSON_GetArrayItem(list, i);
        cJSON *sid = cJSON_GetObjectItem(it, "sid");
        cJSON *title = cJSON_GetObjectItem(it, "title");
        cJSON *time = cJSON_GetObjectItem(it, "time");
        snprintf(t->会话sid[i], sizeof(t->会话sid[i]), "%s",
                 cJSON_IsString(sid) ? sid->valuestring : "");
        snprintf(t->会话题[i], sizeof(t->会话题[i]), "%s",
                 cJSON_IsString(title) ? title->valuestring : "（无标题）");
        snprintf(t->会话时[i], sizeof(t->会话时[i]), "%s",
                 cJSON_IsString(time) ? time->valuestring : "");
    }
    cJSON_Delete(list);

    t->选会话 = 1;
    snprintf(t->state, sizeof(t->state), "Enter 打开 · d 删除 · Esc 取消");
}

static void 清空会话界面(TUI *t) {
    删到行(t, 0);
    free(t->lines);
    t->lines = NULL;
    t->line_cap = t->scroll = 0;
    for (int i = 0; i < t->排队数; i++) free(t->排队[i]);
    memset(t->排队, 0, sizeof(t->排队));
    t->排队数 = t->命令排队数 = 0;
    t->队列提示 = NULL;
    sb_free(&t->日志);
    t->日志行首 = t->日志行数 = t->日志折宽 = t->日志尾宽 = 0;
    t->日志新行 = t->日志已裁 = t->日志转义 = 0;
    t->日志已分行 = 0;
    t->看日志 = t->日志滚动 = 0;
    sb_free(&t->live);
    sb_free(&t->思考显示);
    t->live_on = t->live_start = t->thinking_on = t->思考块行数 = 0;
    t->思考起始行 = -1;
    t->input_len = 0;
    t->input_pos = 0;
    t->input[0] = t->上一消息作者[0] = t->上次正文作者[0] = '\0';
    t->上次正文哈希 = 0;
    t->上次正文时间 = 0;
}

static void 打开会话ID(TUI *t, const char *id) {
    if (!id || !*id) return;
    if (session_load(t->sess, id) != 0) {
        加折行(t, "", "系统: 读取会话失败", COL_SYS);
        return;
    }

    清空会话界面(t);

    char buf[256];
    snprintf(buf, sizeof(buf), "系统: 已打开会话 %s", id);
    加折行(t, "", buf, COL_SYS);

    int 轮 = 0;
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, t->sess->messages) {
        cJSON *role = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(role)) continue;
        char *正文 = message_text(m);

        if (!strcmp(role->valuestring, "user") && 正文[0]) {
            if (!str_starts(正文, ARCHIVE_BEGIN)) {
                消息分隔(t, "你");
                加折行(t, "你: ", 正文, COL_USER);
                轮++;
            }
        } else if (!strcmp(role->valuestring, "assistant")) {
            if (正文[0]) {
                消息分隔(t, "AI");
                StrBuf 净;
                sb_init(&净);
                const char *回放文 = 正文;
                if (t->theme.剥markdown) {
                    剥markdown(正文, &净);
                    if (净.data && 净.len) 回放文 = 净.data;
                }
                加折行(t, "AI: ", 回放文, COL_AI);
                sb_free(&净);
            }
            cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
            if (cJSON_IsArray(tcs)) {
                cJSON *tc = NULL;
                cJSON_ArrayForEach(tc, tcs) {
                    cJSON *fn = cJSON_GetObjectItem(tc, "function");
                    cJSON *nm = fn ? cJSON_GetObjectItem(fn, "name") : NULL;
                    if (cJSON_IsString(nm)) {
                        char b2[256];
                        snprintf(b2, sizeof(b2), "▶ %s", nm->valuestring);
                        加折行(t, "", b2, COL_TOOL);
                    }
                }
            }
        } else if (!strcmp(role->valuestring, "tool")) {
            if (正文[0]) {
                char *短 = utf8_truncate_dup(正文, 120);
                加折行(t, "", 短, COL_TOOL);
                free(短);
            }
        }
        free(正文);
    }
    snprintf(buf, sizeof(buf), "系统: （共 %d 轮，PgUp/PgDn 翻页，可以接着聊）", 轮);
    加折行(t, "", buf, COL_SYS);
    t->选会话 = 0;
    snprintf(t->state, sizeof(t->state), "就绪");
}

static void 打开会话(TUI *t, const char *arg) {
    cJSON *list = memory_list_sessions(t->cfg);
    int n = cJSON_GetArraySize(list);
    if (n == 0) { 加折行(t, "", "系统: 还没有历史会话", COL_SYS); cJSON_Delete(list); return; }
    int 序号 = atoi(arg);
    int 上限 = n > t->theme.会话条数 ? t->theme.会话条数 : n;
    if (上限 > 会话上限) 上限 = 会话上限;
    if (序号 < 1 || 序号 > 上限) {
        加折行(t, "", "系统: 用法 /open 1  （序号从 1 开始）", COL_SYS);
        cJSON_Delete(list);
        return;
    }
    cJSON *it = cJSON_GetArrayItem(list, 序号 - 1);
    cJSON *sid = cJSON_GetObjectItem(it, "sid");
    char id[80] = {0};
    if (cJSON_IsString(sid)) snprintf(id, sizeof(id), "%s", sid->valuestring);
    cJSON_Delete(list);
    打开会话ID(t, id);
}

static void 逐行加(TUI *t, const char *text, int color) {
    char *copy = str_dup(text ? text : "");
    char *save = NULL;
    for (char *ln = strtok_r(copy, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save))
        加折行(t, "", ln, color);
    free(copy);
}

static void 开始请求(TUI *t) {
    t->队列提示 = NULL;
    t->busy = 1;
    t->请求开始 = 现在秒2();
    t->首字已到 = 0;
    snprintf(t->state, sizeof(t->state), "%s", 等待文案(t));
    重绘(t);
}

/* 找最新的一张图片：用户不给路径时用。 */
static char *最新图片(const char *工作区) {
    /* 系统相册目录写死；工作区里的 03-临时 跟着 cfg->workspace 走 */
    static const char *固定目录[] = {
        "/sdcard/DCIM/Screenshots", "/sdcard/Pictures/Screenshots",
        "/sdcard/Pictures", "/sdcard/Download", NULL
    };
    char 临时目录[MAX_PATH_LEN];
    snprintf(临时目录, sizeof(临时目录), "%s/03-临时",
             工作区 && *工作区 ? 工作区 : MXY_DEFAULT_WORKSPACE);
    const char *目录[6];
    int 目录数 = 0;
    for (int i = 0; 固定目录[i]; i++) 目录[目录数++] = 固定目录[i];
    目录[目录数++] = 临时目录;
    目录[目录数] = NULL;
    const char *后缀[] = {".png", ".jpg", ".jpeg", ".webp", ".gif", NULL};
    char *best = NULL;
    long best_t = 0;
    for (int d = 0; 目录[d]; d++) {
        char **names = NULL;
        int n = 0;
        if (list_dir(目录[d], &names, &n) != 0) continue;
        for (int i = 0; i < n; i++) {
            int 像 = 0;
            for (int k = 0; 后缀[k]; k++)
                if (str_ends(names[i], 后缀[k])) { 像 = 1; break; }
            if (!像) continue;
            char *full = path_join(目录[d], names[i]);
            long t = file_mtime(full);
            if (t > best_t) { best_t = t; free(best); best = full; }
            else free(full);
        }
        free_list(names, n);
    }
    return best;
}

static void 附加图片(TUI *t, const char *arg) {
    char *path = *arg ? str_dup(arg) : 最新图片(t->cfg ? t->cfg->workspace : NULL);
    if (!path) {
        加折行(t, "", "系统: 没找到图片。用法 /img 图片路径，例如 /img /sdcard/DCIM/Screenshots/a.jpg", COL_SYS);
        重绘(t);
        return;
    }
    char err[256];
    if (session_attach_image(t->sess, path, err, sizeof(err)) == 0) {
        char buf[512];
        int n = session_pending_image_count(t->sess);
        snprintf(buf, sizeof(buf), "系统: 已附加图片（共 %d 张），下一条消息一起发送：%s", n, path);
        加折行(t, "", buf, COL_SYS);
    } else {
        char buf[512];
        snprintf(buf, sizeof(buf), "系统: 附加失败：%s", err);
        加折行(t, "", buf, COL_SYS);
    }
    free(path);
    重绘(t);
}

/* 启动时核对指标项名，写错的提示一次。 */
static void 校验指标项(TUI *t) {
    static const char *可用[指标数] = {"上下文", "缓存", "入", "出", "速度", "首字", "阈值", "模型", "思考", "未命中输入"};
    char 副本[256];
    snprintf(副本, sizeof(副本), "%s", t->theme.指标显示);
    StrBuf 未知;
    sb_init(&未知);
    char *cursor = 副本;
    char *tok = NULL;
    while ((tok = 下一个项(&cursor)) != NULL) {
        int 认得 = 0;
        for (int i = 0; i < 指标数; i++) if (!strcmp(tok, 可用[i])) { 认得 = 1; break; }
        if (!认得) {
            if (未知.len) sb_append(&未知, "、");
            sb_append(&未知, tok);
        }
    }
    if (未知.len) {
        StrBuf msg;
        sb_init(&msg);
        sb_printf(&msg, "系统: 界面.txt 的指标栏显示里有不认识的项：%s（已忽略）。可用："
                        "未命中输入/上下文/缓存/入/出/速度/首字/阈值/模型/思考", 未知.data);
        加折行(t, "", msg.data, COL_SYS);
        sb_free(&msg);
    }
    sb_free(&未知);
}

/* 9.1.6 /del N —— 删掉第 N 个历史会话（编号跟 /history 列表一致） */
static void 命令_删会话(TUI *t, const char *arg) {
    cJSON *list = memory_list_sessions(t->cfg);
    int n = cJSON_GetArraySize(list);
    if (n == 0) { 加折行(t, "", "系统: 还没有历史会话", COL_SYS); cJSON_Delete(list); return; }

    int 序号 = atoi(arg);
    int 上限 = n > t->theme.会话条数 ? t->theme.会话条数 : n;
    if (上限 > 会话上限) 上限 = 会话上限;
    if (序号 < 1 || 序号 > 上限) {
        加折行(t, "", "系统: 用法 /del 1  （序号看 /history，从 1 开始）", COL_SYS);
        cJSON_Delete(list);
        return;
    }

    cJSON *it = cJSON_GetArrayItem(list, 序号 - 1);
    cJSON *sid = cJSON_GetObjectItem(it, "sid");
    char id[80] = {0};
    if (cJSON_IsString(sid)) snprintf(id, sizeof(id), "%s", sid->valuestring);
    cJSON_Delete(list);
    if (!id[0]) { 加折行(t, "", "系统: 这一条没有会话 ID，没删", COL_SYS); return; }

    if (memory_delete_session(t->cfg, id) != 0) {
        char buf[256];
        snprintf(buf, sizeof(buf), "系统: 删除失败 %s", id);
        加折行(t, "", buf, COL_SYS);
        return;
    }
    /* 删的正好是当前开着的这条：换个新会话，别继续挂在已经不存在的文件上 */
    if (!strcmp(t->sess->sid, id)) {
        session_reset(t->sess);
        清空会话界面(t);
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "系统: 已删除会话 %s", id);
    加折行(t, "", buf, COL_SYS);
}

/* 9.1.6 /retry —— 把最后一条用户消息取出来重新发一遍 */
static void 命令_重试(TUI *t) {
    char *上一条 = session_take_last_user(t->sess);
    if (!上一条 || !*上一条) {
        free(上一条);
        加折行(t, "", "系统: 没有可以重发的消息", COL_SYS);
        return;
    }

    消息分隔(t, "你");
    加折行(t, "你: ", 上一条, COL_USER);
    开始请求(t);
    int rc = session_send(t->sess, 上一条);
    free(上一条);
    t->busy = 0;
    t->tool_running = 0;
    ui_on_thinking_done(t);
    t->请求开始 = 0;
    载入主题(t);
    snprintf(t->state, sizeof(t->state), "%s", rc == 0 ? t->theme.就绪文案 : "出错");
    重绘(t);
}

/* /plan：目标模式（只读理解 → 出方案 → 停） */
static void 命令_plan(TUI *t, const char *arg) {
    if (!arg[0]) {
        加折行(t, "", "系统: 用法 /plan <目标>，例：/plan 看看 03-临时 有什么能删", COL_SYS);
        重绘(t);
        return;
    }
    char 目录[MAX_PATH_LEN];
    config_dir(t->cfg, 目录, sizeof(目录));
    char *模板路径 = path_join(目录, "plan.md");
    char *模板 = 模板路径 ? read_file(模板路径, NULL) : NULL;
    free(模板路径);

    static const char 兜底[] =
        "用户带了 /plan 前缀，后面那句话就是目标。先只读理解，再给方案。\n"
        "严禁改文件、严禁打包、严禁安装、严禁动真机。\n"
        "工具只有 读文件/列目录/搜内容/取网页/只读命令。\n"
        "\n目标：{{目标}}\n"
        "\n要求：\n"
        "1. 先用最少的命令把现状查清，一条命令能查完的不要拆成三条。\n"
        "2. 输出 3~5 步方案。每步写清：涉及哪个文件（带行号）、怎么改、怎么验证、失败停在哪。\n"
        "3. 最后写回滚：改哪个文件就先备份哪个。\n"
        "4. 全程 5~10 轮内结束。查不到的直说「查不到」，不要猜。\n"
        "5. 说完就停，不要自己动手，等我下明确的执行指令。\n";

    char *提示词 = str_replace_all(模板 ? 模板 : 兜底, "{{目标}}", arg);
    free(模板);
    if (!提示词) {
        加折行(t, "", "系统: 拼提示词失败，/plan 未执行", COL_SYS);
        重绘(t);
        return;
    }

    消息分隔(t, "你");
    char 抬头[1100];
    snprintf(抬头, sizeof(抬头), "/plan %s", arg);
    加折行(t, "你: ", 抬头, COL_USER);
    加折行(t, "", "系统: 只读模式，只能读不能写；出方案就停", COL_SYS);

    开始请求(t);
    core_set_readonly(1);
    int rc = session_send(t->sess, 提示词);
    core_set_readonly(0);
    free(提示词);
    t->busy = 0;
    t->tool_running = 0;
    ui_on_thinking_done(t);
    t->请求开始 = 0;
    载入主题(t);
    snprintf(t->state, sizeof(t->state), "%s", rc == 0 ? t->theme.就绪文案 : "出错");
    重绘(t);
    return;
}

static void 处理命令(TUI *t, const char *input) {
    char name[64], arg[1024];
    if (!commands_parse(input, name, sizeof(name), arg, sizeof(arg))) return;

    if (!strcmp(name, "img")) {
        附加图片(t, arg);
        return;
    }

    const Command *cmd = commands_find(name);
    if (!cmd) {
        char buf[256];
        snprintf(buf, sizeof(buf), "系统: 没有这个命令：/%s   输入 /help 看全部", name);
        加折行(t, "", buf, COL_SYS);
        return;
    }

    if (!strcmp(cmd->type, "提示词")) {
        if (!cmd->arg[0]) { 加折行(t, "", "系统: 这条命令没配置内容，去 配置/命令.txt 补上", COL_SYS); return; }
        消息分隔(t, "你");
        加折行(t, "你: ", cmd->arg, COL_USER);
        开始请求(t);
        int rc = session_send(t->sess, cmd->arg);
        t->busy = 0;
        t->tool_running = 0;
        ui_on_thinking_done(t);
        t->请求开始 = 0;
        while (t->命令排队数 > 0 && !t->选会话 && !t->退出 && !ui_exit_signal) {
            char cmd2[512];
            snprintf(cmd2, sizeof(cmd2), "%s", t->命令排队[0]);
            memmove(t->命令排队[0], t->命令排队[1], sizeof(t->命令排队[0]) * 3);
            t->命令排队数--;
            处理命令(t, cmd2);
        }
        载入主题(t);
        snprintf(t->state, sizeof(t->state), "%s", rc == 0 ? t->theme.就绪文案 : "出错");
        重绘(t);
        return;
    }

    const char *action = cmd->arg[0] ? cmd->arg : name;

    /*
     * 8.4.44 /plan：目标模式。后面跟的话是目标，先只读理解→出方案→停下等确认。
     *
     * 为什么不能纯配置：提示词型命令只把 命令.txt 里写死的那段发出去，
     * 用户在命令后面跟的目标（/plan 看看 03-临时）会被丢掉。
     * 这里取 arg，把目标拼进提示词，整轮开只读开关，回来立刻关掉。
     */
    if (!strcmp(action, "plan")) { 命令_plan(t, arg); return; }

    if (!strcmp(action, "help")) {
        char *h = commands_help_text();
        逐行加(t, h, COL_SYS);
        free(h);
    } else if (!strcmp(action, "new")) {
        if (session_reset(t->sess) == 0) {
            清空会话界面(t);
            加折行(t, "", "系统: 已开新会话", COL_SYS);
        } else {
            加折行(t, "", "系统: 新建会话失败，已保留当前会话", COL_SYS);
        }
    } else if (!strcmp(action, "delete")) {
        命令_删会话(t, arg);
    } else if (!strcmp(action, "retry")) {
        命令_重试(t);
    } else if (!strcmp(action, "history")) {
        显示历史(t);
    } else if (!strcmp(action, "open")) {
        打开会话(t, arg);
    } else if (!strcmp(action, "quit") || !strcmp(action, "exit")) {
        t->退出 = 1;
    } else if (!strcmp(action, "handoff")) {
        加折行(t, "", "系统: 正在更新交接文档…", COL_SYS);
        重绘(t);
        if (handoff_update(t->sess))
            加折行(t, "", "系统: 交接文档已更新", COL_SYS);
        else
            加折行(t, "", "系统: 交接文档没更新成功（模型没写文件或请求失败），稍后再试", COL_SYS);
    } else if (!strcmp(action, "project")) {
        if (arg[0]) {
            snprintf(t->sess->当前工程, sizeof(t->sess->当前工程), "%s", arg);
            char buf[512];
            snprintf(buf, sizeof(buf), "系统: 当前工程：%s", arg);
            加折行(t, "", buf, COL_SYS);
        } else 加折行(t, "", "系统: 用法 /project 01-源码/项目名", COL_SYS);
    } else if (!strcmp(action, "model")) {
        char buf[512];
        snprintf(buf, sizeof(buf), "系统: 模型 %s · 强度 %s · %s", t->cfg->model, t->cfg->reasoning, t->cfg->endpoint);
        加折行(t, "", buf, COL_SYS);
    } else if (!strcmp(action, "tools")) {
        StrBuf sb;
        sb_init(&sb);
        for (int i = 0; i < g_tool_count; i++) {
            if (i) sb_append(&sb, "、");
            sb_append(&sb, g_tools[i].name);
        }
        char buf[2048];
        snprintf(buf, sizeof(buf), "系统: 可用工具 %s", sb.data ? sb.data : "");
        加折行(t, "", buf, COL_SYS);
        sb_free(&sb);
    } else if (!strcmp(action, "kits")) {
        char *k = kits_list_text(t->cfg);
        逐行加(t, k, COL_SYS);
        free(k);
    } else if (!strcmp(action, "compact")) {
        加折行(t, "", "系统: 正在压缩…", COL_SYS);
        重绘(t);
        if (session_compress_auto(t->sess))
            加折行(t, "", "系统: 压缩完成", COL_SYS);
        else
            加折行(t, "", "系统: 还没到压缩阈值，不用压", COL_SYS);
    } else {
        char buf[256];
        snprintf(buf, sizeof(buf), "系统: /%s 的动作「%s」内核不认识", name, action);
        加折行(t, "", buf, COL_SYS);
    }
    重绘(t);
}

/* ============================================================
 * 输入
 * ============================================================ */

static int 读一个字符(char *out, int maxlen) {
    unsigned char c;
    ssize_t n;
    do {
        n = read(STDIN_FILENO, &c, 1);
    } while (n < 0 && errno == EINTR && !ui_exit_signal);
    if (n == 0) return 0;      /* 明确 EOF 才退界面 */
    if (n < 0) return -1;      /* 被打断/读失败：这轮没字，界面不退 */

    if (c == 0x1b) {
        /* 方向键/翻页键是 ESC 开头的一串，尽量一次读全，
           否则按方向键会被当成单独的 ESC（= 中断） */
        unsigned char seq[8];
        int m = 0;
        while (m < (int)sizeof(seq) - 1) {
            fd_set fds;
            struct timeval tv = {0, 30000};
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) break;
            if (read(STDIN_FILENO, &seq[m], 1) != 1) break;
            m++;
            unsigned char last = seq[m - 1];
            if (last == '~') break;
            if (m >= 2 && last >= 'A' && last <= 'Z') break;
            if (m == 1 && last != '[') break;
        }
        if (m >= 2 && seq[0] == '[') {
            int k = 0;
            out[k++] = 0x1b;
            for (int i = 0; i < m && k < maxlen - 1; i++) out[k++] = (char)seq[i];
            out[k] = '\0';
            return k;
        }
        out[0] = 0x1b;
        out[1] = '\0';
        return 1;
    }

    if (c < 0x80) { out[0] = (char)c; out[1] = '\0'; return 1; }

    /* 9.1.5：多字节字符不再靠 100ms 超时猜，按字节数攒够才交出去 */
    unsigned char 首 = c;
    for (;;) {
        int m = 拼utf8(首, out);
        if (m > 0) {
            if (m >= maxlen) m = maxlen - 1;
            out[m] = '\0';
            return m;
        }
        /* 9.1.30：慢输入（蓝牙键盘、系统卡顿）超时先重试一次，
         * 第二次还凑不齐才丢半截。返回 -1 = 这次没字，但界面不退出。 */
        int 等 = wait_for_input(300);
        if (等 == 0) 等 = wait_for_input(300);
        if (等 <= 0) { 拼字复位(); out[0] = '\0'; return -1; }
        ssize_t r;
        do { r = read(STDIN_FILENO, &首, 1); } while (r < 0 && errno == EINTR && !ui_exit_signal);
        if (r <= 0) { 拼字复位(); return r == 0 ? 0 : -1; }
    }
}

/* ============================================================
 * 生命周期
 * ============================================================ */

void ui_init(UI *ui, Config *cfg, Session *sess) {
    TUI *t = calloc(1, sizeof(TUI));
    ui->tui = t;
    if (!t) return;
    t->cfg = cfg;
    t->sess = sess;
    t->scroll = 0;
    t->input_len = 0;
    t->input_pos = 0;
    t->input[0] = '\0';
    snprintf(t->state, sizeof(t->state), "就绪");
    t->思考起始行 = -1;
    sb_init(&t->思考显示);
    sb_init(&t->live);
    sb_init(&t->日志);
    t->看日志 = 0;
    t->日志滚动 = 0;
    载入主题(t);
    校验指标项(t);
    g_tui = t;
}

/* 往输入缓冲追加字节；超长时明确提示，不静默丢弃 */
static void 追加输入(TUI *t, const char *s, size_t n) {
    if (t->input_len + (int)n >= (int)sizeof(t->input) - 1) {
        snprintf(t->state, sizeof(t->state), "内容超长（上限 8K），请分次发送");
        重绘(t);
        return;
    }
    /* 9.1.5 兜底闸：非法 UTF-8 字节一律丢掉，既不显示也不发出去 */
    {
        char 干净[8192];
        /* 只留合法utf8 不知道 dst 多大，这里显式给它上界（调用方的 n 现在都 < 8191，
           但别再靠调用方自觉） */
        size_t 输入长 = n < sizeof(干净) ? n : sizeof(干净) - 1;
        size_t 留 = 只留合法utf8(s, 输入长, 干净);
        if (留 == 0) return;
        /* 9.1.6：插在光标位置，不是永远追加到末尾 */
        if (t->input_pos < 0) t->input_pos = 0;
        if (t->input_pos > t->input_len) t->input_pos = t->input_len;
        int 尾 = t->input_len - t->input_pos;
        memmove(t->input + t->input_pos + 留, t->input + t->input_pos, (size_t)尾 + 1);
        memcpy(t->input + t->input_pos, 干净, 留);
        t->input_len += (int)留;
        t->input_pos += (int)留;
        t->input[t->input_len] = '\0';
    }
    if (t->待发至 > 0) {
        t->待发至 = 现在秒2() + 1.0;   /* 还在继续说，把发送往后推 */
        snprintf(t->state, sizeof(t->state), "继续说… 停 1 秒自动发送");
    }
    重绘输入(t);
}

/* 提交当前输入框：一次回车 = 一条消息。自动续不算用户新消息，不重置配额。 */
static void 提交输入_内(TUI *t, int 自动续);

static void 提交输入(TUI *t) { 提交输入_内(t, 0); }

static void 提交输入_内(TUI *t, int 自动续) {
    if (t->input_len == 0) return;

    if (!自动续) hooks_reset_retry();

    char *input = str_dup(t->input);
    if (!input) return;
    t->待发至 = 0;
    t->队列提示 = NULL;
    t->input[0] = '\0';
    t->input_len = 0;
    t->input_pos = 0;
    t->scroll = 0;

    char *str = str_trim_inplace(input);
    if (!*str) { free(input); 重绘(t); return; }

    if (!自动续) 压输入历史(t, str);

    日志加(t, "\n──────── 你 ────────\n");
    日志加(t, str);
    日志加(t, "\n");

    if (commands_is_command(str)) {
        处理命令(t, str);
        free(input);
        return;
    }

    消息分隔(t, "你");
    加折行(t, "你: ", str, COL_USER);
    开始请求(t);
    int rc = session_send(t->sess, str);
    t->busy = 0;
    t->tool_running = 0;
    ui_on_thinking_done(t);
    t->请求开始 = 0;

    while (t->命令排队数 > 0 && !t->选会话 && !t->退出 && !ui_exit_signal) {
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "%s", t->命令排队[0]);
        memmove(t->命令排队[0], t->命令排队[1], sizeof(t->命令排队[0]) * 3);
        t->命令排队数--;
        处理命令(t, cmd);
    }

    载入主题(t);
    if (rc == 0) snprintf(t->state, sizeof(t->state), "%s", t->theme.就绪文案);
    else snprintf(t->state, sizeof(t->state), "出错");
    重绘(t);
    free(input);
}

/* 处理一个按键；返回 1 = 退出（原来那句 break） */
/* 按键分派拆成四段：返回 -1 = 不归我，0 = 已处理，1 = 退出 */

static int 选会话按键(TUI *t, const char *ch, int n) {
    if (!t->选会话) return -1;

    if (n == 1 && (ch[0] == '\r' || ch[0] == '\n')) {
        if (t->会话条数 > 0) {
            char id[80];
            snprintf(id, sizeof(id), "%s", t->会话sid[t->会话选中]);
            t->选会话 = 0;
            打开会话ID(t, id);
        }
        重绘(t);
        return 0;
    }
    if (n == 1 && ch[0] == 0x1b) {
        t->选会话 = 0;
        snprintf(t->state, sizeof(t->state), "就绪");
        重绘(t);
        return 0;
    }
    if (n == 1 && ch[0] == 0x03) { t->退出 = 1; return 1; }
    /* 9.1.6：d = 删掉当前选中的那条会话（列表里编号看得见，不再问一遍） */
    if (n == 1 && (ch[0] == 'd' || ch[0] == 'D')) {
        if (t->会话条数 > 0 && t->会话sid[t->会话选中][0]) {
            char 名[80];
            snprintf(名, sizeof(名), "%s", t->会话sid[t->会话选中]);
            if (memory_delete_session(t->cfg, 名) == 0) {
                /* 当前这条如果正开着，会话对象已经没了，别继续挂在上面 */
                if (!strcmp(t->sess->sid, 名)) session_reset(t->sess);
                snprintf(t->state, sizeof(t->state), "已删除会话 %s", 名);
                显示历史(t);
            } else {
                snprintf(t->state, sizeof(t->state), "删除失败：%s", 名);
                重绘(t);
            }
        }
        return 0;
    }
    if (n >= 3 && ch[0] == 0x1b && ch[1] == '[') {
        const char *k = ch + 2;
        if (!strcmp(k, "A") && t->会话选中 > 0) t->会话选中--;
        else if (!strcmp(k, "B") && t->会话选中 + 1 < t->会话条数) t->会话选中++;
        重绘(t);
        return 0;
    }
    return 0;
}

/* ESC 单按（三态）：取消待发 / 退出数据视图 / 中断请求。
 * 从 转义序列按键 拆出来的，逻辑一字未改。 */
static void 转义序列按键_ESC(TUI *t) {
    /* 正在等自动发送：ESC 只取消等待，内容还在输入框里 */
    if (t->待发至 > 0) {
        t->待发至 = 0;
        snprintf(t->state, sizeof(t->state), "已取消自动发送，内容还在输入框");
        重绘(t);
        return;
    }
    /* 正在数据视图：ESC 只返回对话，不打断请求 */
    if (t->看日志) {
        t->看日志 = 0;
        重绘(t);
        return;
    }
    g_llm_abort = 1;
    snprintf(t->state, sizeof(t->state), "已中断");
    重绘(t);
    return;
}

/* 括号粘贴：ESC[200~ …… ESC[201~ 之间的字节全当正文，回车只算换行。
 * 从 转义序列按键 拆出来的，逻辑一字未改。 */
static void 转义序列按键_粘贴(TUI *t) {
    int 越界 = 0;
    for (;;) {
        unsigned char c = 0;
        ssize_t r;
        do { r = read(STDIN_FILENO, &c, 1); } while (r < 0 && errno == EINTR);
        if (r <= 0) break;
        if (c == 0x1b) {
            /* 可能是结束标记 ESC[201~ */
            unsigned char tail[5];
            int m = 0;
            while (m < 5) {
                fd_set fds;
                struct timeval tv = {0, 20000};
                FD_ZERO(&fds);
                FD_SET(STDIN_FILENO, &fds);
                if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) break;
                if (read(STDIN_FILENO, &tail[m], 1) != 1) break;
                m++;
            }
            if (m == 5 && tail[0] == '[' && !strncmp((char *)tail + 1, "201~", 4)) break;
            /* 不是结束符：把 ESC 和后续字节当正文 */
            追加输入(t, " ", 1);
            for (int i = 0; i < m; i++) 追加输入(t, (char *)&tail[i], 1);
            continue;
        }
        if (c == '\r' || c == '\n') {
            /* CRLF 只算一个换行，别变成空两行 */
            static int 上个是回车 = 0;
            if (c == '\n' && 上个是回车) { 上个是回车 = 0; continue; }
            上个是回车 = (c == '\r');
            追加输入(t, "\n", 1);
            continue;
        }
        if (c == '\t') { 追加输入(t, "\t", 1); continue; }
        if (c < 0x20) continue;
        {
            /* 9.1.5：粘贴也按字符攒够再入缓冲，不留半截汉字 */
            char 一个[8] = {0};
            if (c < 0x80) { 拼字复位(); 一个[0] = (char)c; 一个[1] = '\0'; }
            else if (拼utf8(c, 一个) <= 0) continue;
            追加输入(t, 一个, strlen(一个));
        }
        if (t->input_len >= (int)sizeof(t->input) - 2) { 越界 = 1; break; }
    }
    snprintf(t->state, sizeof(t->state), "%s",
             越界 ? "粘贴内容太长，已截到 8K" : t->theme.就绪文案);
    重绘(t);
    return;
}

/* 光标：ESC[D=← / ESC[C=→。认了返回 1，不是光标键返回 0。
 * 从 转义序列按键 拆出来的，逻辑一字未改。 */
static int 转义序列按键_光标(TUI *t, const char *k) {
    if (!strcmp(k, "D")) {
        if (t->input_pos > 0) t->input_pos = 前一字符起(t, t->input_pos);
        重绘输入(t);
        return 1;
    }
    if (!strcmp(k, "C")) {
        if (t->input_pos < t->input_len) t->input_pos = 后一字符末(t, t->input_pos);
        重绘输入(t);
        return 1;
    }
    return 0;
}

/* 滚动：↑↓ PgUp PgDn Home End；看日志时滚日志，否则滚对话区。
 * 认了返回 1，不认识返回 0。从 转义序列按键 拆出来的，逻辑一字未改。 */
static int 转义序列按键_滚动(TUI *t, const char *k) {
    int 页 = t->chat_h > 1 ? t->chat_h - 1 : 1;

    /* 9.1.9：↑↓ 只滚对话，不再调输入历史（Termux 在 alt screen 里
       手指一抹就是几十个 ESC[A，会把以前说过的话灌进输入框再发出去）。
       调历史改到 Ctrl+P / Ctrl+N。 */
    if (!strcmp(k, "A")) {
        if (t->看日志) {
            t->日志滚动++;
            if (t->日志滚动 > t->日志行数) t->日志滚动 = t->日志行数;
        } else if (t->scroll < t->line_count) t->scroll++;
        重绘(t);
        return 1;
    }
    if (!strcmp(k, "B")) {
        if (t->看日志) {
            t->日志滚动--;
            if (t->日志滚动 < 0) t->日志滚动 = 0;
        } else if (t->scroll > 0) t->scroll--;
        重绘(t);
        return 1;
    }
    if (!strcmp(k, "5~")) {
        if (t->看日志) {
            t->日志滚动 += 页;
            if (t->日志滚动 > t->日志行数) t->日志滚动 = t->日志行数;
        } else {
            t->scroll += 页;
            if (t->scroll > t->line_count) t->scroll = t->line_count;
        }
        重绘(t);
        return 1;
    }
    if (!strcmp(k, "6~")) {
        if (t->看日志) {
            t->日志滚动 -= 页;
            if (t->日志滚动 < 0) t->日志滚动 = 0;
        } else {
            t->scroll -= 页;
            if (t->scroll < 0) t->scroll = 0;
        }
        重绘(t);
        return 1;
    }
    if (!strcmp(k, "H")) {
        t->scroll = t->line_count;
        重绘(t);
        return 1;
    }
    if (!strcmp(k, "F")) {
        t->scroll = 0;
        重绘(t);
        return 1;
    }
    return 0;
}

static int 转义序列按键(TUI *t, const char *ch, int n) {
    if (n == 1 && ch[0] == 0x1b) {
        转义序列按键_ESC(t);
        return 0;
    }

    /*
     * 括号粘贴：ESC[200~ …… ESC[201~ 之间的内容全部当正文，
     * 里面的回车换行只换成空格，绝不提交。
     * 这样粘一大段带换行的文字就是“一次输入一条消息”。
     */
    if (n >= 6 && ch[0] == 0x1b && ch[1] == '[' && !strncmp(ch + 2, "200~", 4)) {
        转义序列按键_粘贴(t);
        return 0;
    }

    if (n >= 3 && ch[0] == 0x1b && ch[1] == '[') {
        const char *k = ch + 2;
        /* 9.1.6 光标：ESC[D=← / ESC[C=→ */
        if (转义序列按键_光标(t, k)) return 0;
        if (转义序列按键_滚动(t, k)) return 0;
        return 0;
    }
    return -1;
}


static int 行编辑按键(TUI *t, const char *ch, int n) {
    /* 9.1.9：Ctrl+P / Ctrl+N 调输入历史（readline 传统键位），替掉原来的 ↑↓ */
    if (n == 1 && (ch[0] == 0x10 || ch[0] == 0x0e)) {
        if (ch[0] == 0x10) 翻输入历史(t, -1);
        else 翻输入历史(t, +1);
        return 0;
    }

    /* 9.1.6 行编辑：Ctrl+A 行首 / Ctrl+E 行尾 / Ctrl+U 清空 / Ctrl+W 删前一个词 */
    if (n == 1 && (ch[0] == 0x01 || ch[0] == 0x05 || ch[0] == 0x15 || ch[0] == 0x17)) {
        if (ch[0] == 0x01) t->input_pos = 0;
        else if (ch[0] == 0x05) t->input_pos = t->input_len;
        else if (ch[0] == 0x15) {
            t->input[0] = '\0';
            t->input_len = 0;
            t->input_pos = 0;
        } else 删前一词(t);
        重绘输入(t);
        return 0;
    }

    if (n == 1 && (ch[0] == 0x7f || ch[0] == 0x08)) {
        /* 9.1.6：删光标前那个字符，不是末尾 */
        if (t->input_pos > 0) {
            删光标前一字符(t);
            重绘(t);
        }
        return 0;
    }

    if (n >= 1 && (unsigned char)ch[0] >= 0x20) {
        追加输入(t, ch, (size_t)n);
        return 0;
    }
    return -1;
}

static int 提交或回车(TUI *t, const char *ch, int n) {
    if (n == 1 && ch[0] == '\r') {
        if (t->input_len == 0) return 0;

        /* 斜杠命令不用等，立刻交给程序 */
        if (t->input[0] == '/' && commands_is_command(t->input)) {
            提交输入(t);
            return 0;
        }

        /* 8.4.43：回车就是“发这条”。紧跟着还有字节 = 一整块
           粘贴/语音，回车只当正文换行，整块收完再一次发出去。 */
        if (紧接还有字节(40)) {
            追加输入(t, "\n", 1);
            return 0;
        }
        提交输入(t);
        return 0;

    }

    /*
     * 换行符不提交：语音输入/软键盘粘贴常带 LF，
     * 旧版把每个 LF 都当回车，一段长话就被拆成好几条消息。
     * 这里当正文里的空格收下，等用户真正按回车再整条提交。
     */
    if (n == 1 && ch[0] == '\n') {
        追加输入(t, " ", 1);
        return 0;
    }
    return -1;
}

static int 处理按键(TUI *t, const char *ch, int n) {
    int r;

    /* 会话选择器优先吃掉按键 */
    r = 选会话按键(t, ch, n);
    if (r >= 0) return r;

    if (n == 1 && ch[0] == 0x03) { t->退出 = 1; return 1; }

    r = 转义序列按键(t, ch, n);
    if (r >= 0) return r;

    r = 行编辑按键(t, ch, n);
    if (r >= 0) return r;

    if (n == 1 && ch[0] == '\t') {
        切换视图(t);
        return 0;
    }

    r = 提交或回车(t, ch, n);
    if (r >= 0) return r;

    return 0;
}

/* 读 ~/.mxy/inbox 的外部输入；返回 1 = 这一轮已处理完（原来那句 continue） */
static int 收外部输入(TUI *t) {
    if (g_inbox_fd >= 0) {
        /*
         * inbox 按「单槽」处理：一次只发最新一条，旧的直接丢掉。
         *
         * 以前是把缓冲区里读到的每一行都挨个送去跑一轮。
         * FIFO 会缓存所有写入，脚本一旦连写 7 个「继续」，
         * 内核就跑 7 轮 —— 用户看到的就是「AI 自己无限回话」。
         */
        char 缓冲[8192];
        ssize_t 读 = read(g_inbox_fd, 缓冲, sizeof(缓冲) - 1);
        if (读 <= 0 && !(读 < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
            /* EOF / EIO / 坏 fd：立刻重开，别继续用一条死掉的通道 */
            入站打开();
        } else if (读 > 0) {
            缓冲[读] = '\0';

            char 最新[4096];
            最新[0] = '\0';
            int 丢弃 = 0;
            char *save = NULL;
            for (char *行 = strtok_r(缓冲, "\n", &save); 行;
                 行 = strtok_r(NULL, "\n", &save)) {
                char *文 = str_trim_inplace(行);
                if (!*文) continue;
                if (最新[0]) 丢弃++;
                snprintf(最新, sizeof(最新), "%s", 文);
            }

            /* 和上一条完全一样就不重复跑（防同一个脚本连写同一句） */
            if (最新[0] && strcmp(最新, t->上次inbox) != 0) {
                snprintf(t->上次inbox, sizeof(t->上次inbox), "%s", 最新);
                if (丢弃 > 0)
                    snprintf(t->state, sizeof(t->state), "外部输入 %d 条，只取最新", 丢弃 + 1);
                snprintf(t->input, sizeof(t->input), "%s", 最新);
                t->input_len = (int)strlen(t->input);
                t->input_pos = t->input_len;
                提交输入(t);
                return 1;
            }
            return 1;
        }
    }
    return 0;
}

int ui_run(UI *ui) {
    TUI *t = (TUI *)ui->tui;
    if (!t) return 1;

    载入主题(t);
    commands_load(t->cfg);
    kits_scan(t->cfg);
    kits_load_default(t->cfg);

    signal(SIGWINCH, 窗口变了);
    /* 后台时收到 SIGTTIN/SIGTTOU 不停止进程 */
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGCONT, 窗口变了);

    /*
     * 入站通道 ~/.mxy/inbox：外部写一行 = 一句用户输入，接在当前会话里。
     * 8.4.26 改 O_RDONLY + 自愈：旧版 O_RDWR 自己既是读端又是写端，
     * 外部写端一关缓冲区会被丢，而且 fd 坏了以后永远不重开。
     */
    if (t->cfg->inbox_on) {
        const char *h = getenv("HOME");
        if (h && *h) {
            char dir[MAX_PATH_LEN];
            snprintf(dir, sizeof(dir), "%s/.mxy", h);
            mkdir_p(dir);
            snprintf(g_inbox_path, sizeof(g_inbox_path), "%s/inbox", dir);
            if (access(g_inbox_path, F_OK) != 0) mkfifo(g_inbox_path, 0600);
            if (access(g_inbox_path, F_OK) == 0) 入站打开();
        }
    } else {
        入站关闭();   /* INBOX=off：任何外部灌进来的话都无视 */
    }
    g_hooks_enabled = 1;   /* 交互模式才跑钩子；mxy -p 不跑，避免套娃 */

    term_alt_on();
    /*
     * 开启“括号粘贴”：终端会把粘贴内容用 ESC[200~ … ESC[201~ 包起来，
     * 这样里面即使有回车也绝不会被当成“发送”。
     * 以前没开这个，粘一段带换行的长文就会在第一个换行处被提交，
     * 剩下的变成插话——用户看到的就是“一次粘贴被拆成两段”。
     */
    term_paste_on();
    if (term_raw_on() != 0) {
        term_alt_off();
        fprintf(stderr, "！终端没进入原始模式，可能不在交互终端里\n");
        return 1;
    }
    term_hide_cursor();
    term_clear();

    算布局(t);
    char head[512];
    snprintf(head, sizeof(head), "MXY %s · 工作区 %s", MXY_VERSION, t->cfg->workspace);
    加折行(t, "", head, COL_SYS);
    /* 9.1.14：12×41 这种窄屏上，长横幅折成 5 行会把首屏挤满，
       连「输入 /help」都被挤出屏幕，所以矮屏只打一行短的 */
    if (t->rows < 14 || t->cols < 44)
        加折行(t, "", "输入 /help 看命令 · Esc 中断", COL_SYS);
    else
        加折行(t, "", "输入 /help 看命令 · PgUp/PgDn 翻页 · Ctrl+P 调上一条输入 · Tab 切数据视图 · 思考中可直接打字插话 · Esc 中断 · Ctrl+C 退出", COL_SYS);

    重绘(t);

    char ch[16];
    double 上次查尺寸 = 0;
    while (!t->退出 && !ui_exit_signal) {
        /*
         * 钩子回传通道：回收已退出的钩子、执行超时强杀；
         * 钩子以 99 退出时，把它请求的「继续」当作用户输入再跑一轮。
         */
        hooks_poll();
        {
            char 续[4096];
            if (hooks_take_retry(续, sizeof(续))) {
                snprintf(t->input, sizeof(t->input), "%s", 续);
                t->input_len = (int)strlen(t->input);
                {
                    char 摘要[96];
                    snprintf(摘要, sizeof(摘要), "%s", 续);
                    snprintf(t->state, sizeof(t->state), "自动续：%.60s", 摘要);
                }
                snprintf(t->上次inbox, sizeof(t->上次inbox), "%s", 续);
                提交输入_内(t, 1);
                continue;
            }
        }
        入站自检();
        /*
         * 主动轮询终端尺寸：安卓切前台/键盘弹收时 SIGWINCH 经常丢，
         * 只靠信号会拿到旧行数，面板就会被画到屏幕外（输入框“消失”）。
         * 这里每 0.4 秒对一次，发现不一致就整屏重画。
         */
        double 现在 = 现在秒2();
        if (现在 - 上次查尺寸 > 0.4) {
            上次查尺寸 = 现在;
            if (该重排(t)) {
                term_clear();
                重绘(t);
            } else if (t->补画至 > 0 && 现在 >= t->补画至) {
                t->补画至 = 0;
                term_clear();
                重绘(t);
            }
        }

        /* 有窗口变化就先整屏重画 */
        if (g_winch) {
            g_winch = 0;
            t->补画至 = 现在秒2() + 0.35;
            term_clear();
            重绘(t);
        }

        int s = wait_for_input(200);
        if (s < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (s > 0) {
            /* 先看是不是外部通过 ~/.mxy/inbox 送进来的话 */
            if (收外部输入(t)) continue;
            /*
             * 关键：poll 说“有事”，可能只是 inbox 有数据。
             * 这时如果直接去读键盘，read(STDIN) 会永远阻塞，整个界面就卡死了。
             * 所以这里再单独确认一次：键盘真的有东西才去读。
             */
            struct pollfd pf = {STDIN_FILENO, POLLIN, 0};
            if (poll(&pf, 1, 0) <= 0 || !(pf.revents & POLLIN)) continue;
        }

        if (s == 0) {
            /* 到点了：把压住的输入整条发出去 */
            if (t->待发至 > 0 && 现在秒2() >= t->待发至) {
                t->待发至 = 0;
                提交输入(t);
            }
            continue;
        }

        int n = 读一个字符(ch, sizeof(ch));
        if (n < 0) continue;      /* 超时丢半截 / 读被打断：不退出界面 */
        if (n == 0) break;        /* 明确 EOF 才退 */

        if (处理按键(t, ch, n)) break;
    }

    term_restore_now();
    return 0;
}

void ui_cleanup(UI *ui) {
    kits_shutdown();
    g_tui = NULL;
    TUI *t = (TUI *)ui->tui;
    if (t) {
        清空会话界面(t);
        free(t);
        ui->tui = NULL;
    }
}
