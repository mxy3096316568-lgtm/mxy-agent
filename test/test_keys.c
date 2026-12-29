/* 按键回归（9.1.15 批 9 加的）：把一串按键喂给 处理按键，每喂完一串把
 * 可观察状态打成一行，整份输出必须与 test/test_keys.golden 一字不差。
 * golden 是「拆完 4 个函数、还没加测试」那一刻的快照：按键认错、漏认、
 * 派发顺序反了，都会在这里露出来。
 *
 * 编译方式见 test/run_tests.sh：test/test_keys.c + src 下除 main.c/ui.c 的源码。
 * 用法：keys <工作区目录>   （标准输入必须是一个 pty，括号粘贴要从里头读字节）
 */
#include "../src/ui.c"
#include <assert.h>
#include <fcntl.h>

static int g_真stdout = -1;

/* 界面渲染（重绘）会往 stdout 吐 ANSI；对账单只要状态行，渲染期间静音 */
static void 静音(void) {
    fflush(stdout);
    int fd = open("/dev/null", O_WRONLY);
    if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
}

static void 出声(void) {
    fflush(stdout);
    assert(g_真stdout >= 0);
    dup2(g_真stdout, STDOUT_FILENO);
}

static void 转义写(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        if (*p == '\n') fputs("\\n", stdout);
        else if (*p == '\t') fputs("\\t", stdout);
        else if (*p < 0x20 || *p == 0x7f) printf("\\x%02x", *p);
        else putchar(*p);
    }
}

static void 打印状态(const char *名, TUI *t, int 返回) {
    出声();
    printf("%-22s rt=%d in=", 名, 返回);
    转义写(t->input);
    printf(" len=%d pos=%d state=", t->input_len, t->input_pos);
    转义写(t->state);
    printf(" lines=%d 看日志=%d 日志滚动=%d scroll=%d"
           " 选会话=%d 会话选中=%d 退出=%d abort=%d 待发=%d"
           " 队列=%d 命令=%d 历史位=%d\n",
           t->line_count, t->看日志, t->日志滚动, t->scroll,
           t->选会话, t->会话选中, t->退出, (int)g_llm_abort, t->待发至 > 0 ? 1 : 0,
           t->排队数, t->命令排队数, t->历史位);
    fflush(stdout);
    静音();
}

static void 喂(TUI *t, const char *名, const char *seq, int n) {
    int r = 处理按键(t, seq, n);
    打印状态(名, t, r);
}

int main(int argc, char **argv) {
    assert(argc >= 2);
    g_真stdout = dup(STDOUT_FILENO);
    assert(g_真stdout >= 0);

    /* 括号粘贴要真的从 stdin 读字节、紧接还有字节要 poll stdin：
       把 stdin 换成一对 pty，测试里往主端写就当字节已到。 */
    int 主端 = posix_openpt(O_RDWR | O_NOCTTY);
    assert(主端 >= 0);
    assert(grantpt(主端) == 0 && unlockpt(主端) == 0);
    const char *从名 = ptsname(主端);
    assert(从名);
    int 从端 = open(从名, O_RDWR | O_NOCTTY);
    assert(从端 >= 0);
    {
        struct termios tio;
        assert(tcgetattr(从端, &tio) == 0);
        cfmakeraw(&tio);
        assert(tcsetattr(从端, TCSANOW, &tio) == 0);
    }
    assert(dup2(从端, STDIN_FILENO) == STDIN_FILENO);
    close(从端);

    Config cfg;
    config_init(&cfg);
    snprintf(cfg.workspace, sizeof(cfg.workspace), "%s", argv[1]);
    assert(mkdir_p(cfg.workspace) == 0);
    Session *s = session_new(&cfg, (SessionCallbacks){0});
    assert(s);
    UI ui = {0};
    ui_init(&ui, &cfg, s);
    TUI *t = ui.tui;
    commands_load(&cfg);

    t->rows = 24;
    t->cols = 80;
    静音();

    /* ---- 普通字符 / 退格 ---- */
    喂(t, "字符a", "a", 1);
    喂(t, "字符中(多字节)", "\xe4\xb8\xad", 3);
    喂(t, "字符b", "b", 1);
    喂(t, "退格7f", "\x7f", 1);
    喂(t, "退格08", "\x08", 1);
    喂(t, "退格(已空)", "\x7f", 1);

    /* ---- 光标：先有内容才有的移动 ---- */
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "abc");
    t->input_pos = t->input_len;
    喂(t, "光标←", "\x1b[D", 3);
    喂(t, "光标←(到头)", "\x1b[D", 3);
    喂(t, "光标←(还在头)", "\x1b[D", 3);
    喂(t, "光标→", "\x1b[C", 3);
    喂(t, "插入到中间", "X", 1);
    喂(t, "退格(中间)", "\x7f", 1);

    /* ---- 行编辑 ---- */
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "hello world");
    t->input_pos = t->input_len;
    喂(t, "Ctrl+W删词", "\x17", 1);
    喂(t, "Ctrl+A行首", "\x01", 1);
    喂(t, "Ctrl+E行尾", "\x05", 1);
    喂(t, "Ctrl+U清空", "\x15", 1);

    /* ---- Tab / LF ---- */
    喂(t, "Tab切视图", "\t", 1);
    喂(t, "Tab切回来", "\t", 1);
    喂(t, "LF变空格", "\n", 1);

    /* ---- 输入历史 Ctrl+P / Ctrl+N ---- */
    压输入历史(t, "旧的一条");
    压输入历史(t, "旧的二条");
    喂(t, "Ctrl+P上翻", "\x10", 1);
    喂(t, "Ctrl+P再上翻", "\x10", 1);
    喂(t, "Ctrl+P到头", "\x10", 1);
    喂(t, "Ctrl+N下翻", "\x0e", 1);
    喂(t, "Ctrl+N翻过尾", "\x0e", 1);
    喂(t, "Ctrl+N翻过尾2", "\x0e", 1);
    t->历史数 = 0;
    t->历史位 = -1;

    /* ---- 滚动：看日志=0 ---- */
    清空会话界面(t);
    for (int i = 0; i < 30; i++) 加一行(t, "roll", COL_AI);
    t->chat_h = 10;
    喂(t, "对话↑", "\x1b[A", 3);
    喂(t, "对话↑", "\x1b[A", 3);
    喂(t, "对话↓", "\x1b[B", 3);
    喂(t, "对话↓到底", "\x1b[B", 3);
    喂(t, "对话PgUp", "\x1b[5~", 4);
    喂(t, "对话PgDn", "\x1b[6~", 4);
    喂(t, "对话Home", "\x1b[H", 3);
    喂(t, "对话End", "\x1b[F", 3);

    /* ---- 滚动：看日志=1 ---- */
    t->看日志 = 1;
    日志加(t, "l1\nl2\nl3\nl4\n");
    更新日志行(t);
    喂(t, "日志↑", "\x1b[A", 3);
    喂(t, "日志↑", "\x1b[A", 3);
    喂(t, "日志↓", "\x1b[B", 3);
    喂(t, "日志PgUp", "\x1b[5~", 4);
    喂(t, "日志PgDn", "\x1b[6~", 4);
    喂(t, "日志Home", "\x1b[H", 3);
    喂(t, "日志End", "\x1b[F", 3);
    /* 未知的 CSI：只重绘，不动状态 */
    喂(t, "未知CSI", "\x1b[9~", 4);

    /* ---- ESC 三件套 ---- */
    /* 1) 看日志=1 时 ESC 只退出数据视图 */
    喂(t, "ESC退日志", "\x1b", 1);
    /* 2) 待发至>0 时 ESC 只取消等待，内容留着 */
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "待发的内容");
    t->input_pos = t->input_len;
    t->待发至 = 现在秒2() + 5.0;
    喂(t, "ESC取消待发", "\x1b", 1);
    /* 3) 都没有时 ESC = 中断 */
    g_llm_abort = 0;
    喂(t, "ESC中断", "\x1b", 1);
    g_llm_abort = 0;

    /* ---- 回车 ---- */
    t->input_len = 0;
    t->input[0] = '\0';
    t->input_pos = 0;
    喂(t, "回车(空输入)", "\r", 1);
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "/help");
    t->input_pos = t->input_len;
    喂(t, "回车(/help)", "\r", 1);

    /* 紧接还有字节：stdin 里塞一个字节，回车就该当换行而不是提交 */
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "粘贴块");
    t->input_pos = t->input_len;
    {
        char 塞 = 'Z';
        assert(write(主端, &塞, 1) == 1);
    }
    喂(t, "回车(后有字节)", "\r", 1);
    {   /* 那个字节还躺在 stdin 上，读掉，别让它跑进后面的粘贴测试 */
        char 丢;
        assert(read(STDIN_FILENO, &丢, 1) == 1);
    }

    /* ---- 括号粘贴 ---- */
    t->input_len = 0;
    t->input[0] = '\0';
    t->input_pos = 0;
    {   /* 粘贴正文 + 结束标记，先塞进 pty，转义序列按键自己会读 */
        const char *粘 = "粘\r\n贴\x1b[201~";
        assert(write(主端, 粘, strlen(粘)) == (ssize_t)strlen(粘));
    }
    喂(t, "粘贴开头", "\x1b[200~", 6);

    /* ---- 会话选择器 ---- */
    t->选会话 = 1;
    t->会话条数 = 2;
    t->会话选中 = 0;
    snprintf(t->会话sid[0], sizeof(t->会话sid[0]), "%s", "sid-a");
    snprintf(t->会话sid[1], sizeof(t->会话sid[1]), "%s", "sid-b");
    喂(t, "选会话↑(到头)", "\x1b[A", 3);
    喂(t, "选会话↓", "\x1b[B", 3);
    喂(t, "选会话↓(到底)", "\x1b[B", 3);
    喂(t, "选会话未知序列", "x", 1);
    喂(t, "选会话d删会话", "d", 1);
    喂(t, "选会话ESC退出", "\x1b", 1);
    assert(t->选会话 == 0);
    t->选会话 = 1;
    t->会话条数 = 0;
    喂(t, "选会话回车(空表)", "\r", 1);
    喂(t, "选会话^C", "\x03", 1);
    t->选会话 = 0;
    t->退出 = 0;
    喂(t, "全局^C", "\x03", 1);
    t->退出 = 0;

    ui_cleanup(&ui);
    session_free(s);
    config_free(&cfg);
    return 0;
}
