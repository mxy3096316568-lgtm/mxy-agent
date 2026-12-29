/* Linked in place of ui.c so the regression can inspect the display cache. */
#include "../src/ui.c"
#include <assert.h>
#include <sys/resource.h>

static void submit_draft(TUI *t, const char *s) {
    t->上次插话时间 = 0;   /* 模拟用户隔一段时间单独发送，不应与上一条合并 */
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", s);
    ui_feed_key('\r');
}

static void expect_row(TUI *t, int index, const char *s) {
    LogRow r = t->日志行[(t->日志行首 + index) % LOG_ROWS];
    assert(r.length == strlen(s));
    assert(!memcmp(t->日志.data + r.start, s, r.length));
}

static void test_log(TUI *t) {
    t->cols = 7;
    日志加(t, "abc\xe4");
    更新日志行(t);
    assert(t->日志已分行 == 3);
    日志加(t, "\xb8\xad\033[");
    更新日志行(t);
    expect_row(t, 0, "abc中");
    日志加(t, "31mD\033]title");
    日志加(t, "\033\\\n\nE");
    更新日志行(t);
    assert(t->日志行数 == 4);
    expect_row(t, 0, "abc中");
    expect_row(t, 1, "D");
    expect_row(t, 2, "");
    expect_row(t, 3, "E");
    t->cols = 12;
    更新日志行(t);
    assert(t->日志行数 == 3);
    expect_row(t, 0, "abc中D");
    char *s = malloc(LOG_BYTES * 3 + 1);
    assert(s);
    memset(s, '\n', LOG_BYTES * 3);
    s[LOG_BYTES * 3] = 0;
    日志加(t, s);
    日志加(t, "tail");
    更新日志行(t);
    assert(t->日志.len <= LOG_BYTES && t->日志.cap <= 2 * LOG_BYTES);
    assert(t->日志行数 == LOG_ROWS);
    expect_row(t, LOG_ROWS - 1, "tail");
    free(s);
    清空会话界面(t);

    /* 长会话的流式思考走真实回调，每个片段到达后增量索引。 */
    char fragment[4097];
    memset(fragment, 'a', sizeof(fragment) - 1);
    fragment[sizeof(fragment) - 1] = 0;
    t->cols = 80;
    t->theme.思考显示 = 思考滚动正文;
    for (int i = 0; i < 4096; i++) {
        ui_on_thinking(fragment, t);
        更新日志行(t);
        assert(t->日志.len <= LOG_BYTES && t->日志行数 <= LOG_ROWS);
        assert(t->思考显示.len <= 2400);
    }
    size_t cache = t->日志.cap + sizeof(t->日志行) + t->思考显示.cap;
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) == 0)
        fprintf(stderr, "16 MiB thinking stream: log/think/index capacity %zu B, process maxrss %ld KiB (Linux)\n", cache, usage.ru_maxrss);
    清空会话界面(t);
}

static void test_merge(TUI *t) {
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "语音前半句");
    t->上次插话时间 = 0;
    ui_feed_key('\r');
    assert(t->排队数 == 1);
    t->input_len = snprintf(t->input, sizeof(t->input), "%s", "后半句");
    ui_feed_key('\r');          /* 0.8 秒内：属于同一句话 */
    assert(t->排队数 == 1);
    assert(!strcmp(t->排队[0], "语音前半句 后半句"));
    free(ui_take_interjection(t));
}

static void test_queues(TUI *t) {
    for (int i = 0; i < 8; i++) {
        char text[16];
        snprintf(text, sizeof(text), "msg%d", i);
        submit_draft(t, text);
    }
    submit_draft(t, "overflow");
    assert(t->排队数 == 8 && !strcmp(t->排队[0], "msg0"));
    assert(t->队列提示 && !strcmp(t->input, "overflow"));
    char *first = ui_take_interjection(t);
    assert(!strcmp(first, "msg0"));
    free(first);
    ui_feed_key('\r');
    assert(t->排队数 == 8 && !strcmp(t->排队[7], "overflow"));
    assert(!t->input_len && !t->队列提示);
    for (int i = 0; i < 4; i++) submit_draft(t, "/help");
    submit_draft(t, "/new");
    assert(t->命令排队数 == 4 && !strcmp(t->命令排队[0], "/help"));
    assert(t->队列提示 && !strcmp(t->input, "/new"));
}

/* 状态栏：固定两层；字段不切开；41 列以上两层都应含操作提示。 */
static void test_status(TUI *t) {
    char 行[8][512];
    for (int cols = 24; cols <= 76; cols++) {
        t->cols = cols;
        t->有面板 = 1;
        t->有竖线 = 1;
        int n = 排状态(t, 行);
        assert(n == 2);
        char 全部[2048] = {0};
        for (int i = 0; i < n; i++) strncat(全部, 行[i], sizeof(全部) - strlen(全部) - 1);
        if (strstr(全部, "[ESC")) assert(strstr(全部, "[ESC 中断]"));
        if (strstr(全部, "[^C")) assert(strstr(全部, "[^C 退出]"));
        if (cols >= 41) {
            assert(strstr(全部, "[ESC 中断]") && strstr(全部, "[^C 退出]"));
            assert(strstr(全部, "第"));
        }
    }
}

int main(int argc, char **argv) {
    assert(argc >= 2);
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
    if (argc == 3) {
        assert(ui_install_exit_signals() == 0 && term_raw_on() == 0);
        signal(SIGWINCH, 窗口变了);
        t->看日志 = 1;
        t->日志滚动 = t->scroll = 200;
        int ok = ui_confirm("fixture-tool", "first-target\n01234567890123456789012345678901234567890123456789\nlast-target", t);
        term_raw_off();
        fprintf(stderr, "confirmation=%d\n", ok);
        assert(ok == atoi(argv[2]));
    } else {
        test_log(t);
        test_merge(t);
        test_status(t);
        test_queues(t);
        t->看日志 = 1;
        重绘(t);
        处理命令(t, "/new");
        assert(!t->排队数 && !t->命令排队数 && !t->input_len);
        assert(!t->日志.data && !t->日志.cap && !t->日志行数 && !t->看日志);
        日志加(t, "new session");
        t->看日志 = 1;
        重绘(t);
        expect_row(t, 0, "new session");
        /* 9.1.14：空会话不落盘（memory_save_version 里那条规则），
           这里先塞一条真实用户消息，session_save 才会真写文件，
           后面的 打开会话ID(sid) 才找得到它。 */
        {
            cJSON *seed = cJSON_CreateObject();
            assert(seed && cJSON_AddStringToObject(seed, "role", "user") &&
                   cJSON_AddStringToObject(seed, "content", "seed message"));
            cJSON_AddItemToArray(s->messages, seed);
        }
        assert(session_save(s) == 0);
        char sid[sizeof(s->sid)];
        snprintf(sid, sizeof(sid), "%s", s->sid);
        submit_draft(t, "unsent");
        submit_draft(t, "/help");
        打开会话ID(t, sid);
        assert(!t->排队数 && !t->命令排队数 && !t->日志行数 && !t->日志.data);
        清空会话界面(t);
        清空会话界面(t);
    }
    ui_cleanup(&ui);
    session_free(s);
    config_free(&cfg);
    return 0;
}
