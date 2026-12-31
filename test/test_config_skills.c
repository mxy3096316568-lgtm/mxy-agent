#define _GNU_SOURCE
#include "commands.h"
#include "config.h"
#include "skills.h"
#include "util.h"
#ifdef TEST_SESSION
#include "core.h"
#endif
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char config_path[] = "配置/config.txt";
static const char policy_path[] = "配置/危险命令.txt";
static const char *deny_open;
static int fail_growth, fail_copy;
static size_t read_bound;
static int counted_reads;

int __real_open(const char *, int, ...);
int __wrap_open(const char *path, int flags, ...) {
    if (deny_open && !strcmp(deny_open, path)) { errno = EACCES; return -1; }
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        int mode = va_arg(ap, int);
        va_end(ap);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}
void *__real_realloc(void *, size_t);
void *__wrap_realloc(void *p, size_t n) {
    if (fail_growth && --fail_growth == 0) { errno = ENOMEM; return NULL; }
    return __real_realloc(p, n);
}
char *__real_str_dup(const char *);
char *__wrap_str_dup(const char *s) {
    if (fail_copy && --fail_copy == 0) { errno = ENOMEM; return NULL; }
    return __real_str_dup(s);
}
char *__real_read_file_limited(const char *, size_t, size_t *, int *);
char *__wrap_read_file_limited(const char *p, size_t n, size_t *len, int *trunc) {
    if (read_bound && str_ends(p, ".md")) {
        assert(n <= read_bound);
        counted_reads++;
    }
    return __real_read_file_limited(p, n, len, trunc);
}
char *__real_read_file(const char *, size_t *);
char *__wrap_read_file(const char *p, size_t *len) {
    assert(!read_bound || !str_ends(p, ".md"));
    return __real_read_file(p, len);
}

static void put_config(const char *extra) {
    FILE *f = fopen(config_path, "w");
    assert(f);
    assert(fputs("WORKSPACE=.\nAPI_KEY=fake-key\nAUTO_ALLOW=off\nAUTO_TITLE=off\nMAX_TURNS=37\n", f) >= 0);
    assert(fputs(extra, f) >= 0 && fclose(f) == 0);
}

static void rejected(Config *cfg) {
    unsigned char before[sizeof(*cfg)];
    memcpy(before, cfg, sizeof(before));
    assert(config_reload(cfg) < 0);
    assert(!memcmp(before, cfg, sizeof(before)));
    assert(cfg->auto_allow == 0 && cfg->max_turns == 37);
    assert(!strcmp(cfg->api_key, "fake-key") && !strcmp(cfg->workspace, "."));
    assert(config_is_dangerous(cfg, "prior-rule"));
}

#ifdef TEST_SESSION
static int warnings, requests;
static void on_text(const char *who, const char *text, void *ud) {
    (void)ud;
    if (!strcmp(who, "系统") && strstr(text, "上次有效配置")) warnings++;
}
/* 在会话的正常入口继续运行到模型桩，以断言收到的是旧配置。 */
int __wrap_llm_chat(const Config *cfg, cJSON *msgs, cJSON *tools,
                    void (*thinking)(const char *, void *), void (*content)(const char *, void *),
                    void *ud, LLMResult *r) {
    (void)msgs; (void)tools; (void)thinking; (void)content; (void)ud;
    assert(!cfg->auto_allow && !strcmp(cfg->api_key, "fake-key"));
    assert(config_is_dangerous(cfg, "prior-rule"));
    llm_result_init(r);
    sb_append(&r->content, "离线回复");
    requests++;
    return LLM_OK;
}
static void verify_notice(Config *cfg) {
    Session *s = session_new(cfg, (SessionCallbacks){.on_text = on_text});
    assert(s);
    int old_warnings = warnings, old_requests = requests;
    assert(session_send(s, "离线测试") == 0);
    assert(warnings == old_warnings + 1 && requests == old_requests + 1);
    session_free(s);
}
#endif

static void test_config(void) {
    Config cfg;
    config_init(&cfg);
    put_config("EXTENSION=ignored\n");
    assert(!write_file(policy_path, "prior-rule\n"));
    assert(!config_load(&cfg, config_path));
    assert(cfg.dangerous_count == 1 && config_is_dangerous(&cfg, "prior-rule"));
    assert(!unlink(config_path));
    rejected(&cfg);
#ifdef TEST_SESSION
    verify_notice(&cfg);
#endif
    assert(!write_file(config_path, ""));
    rejected(&cfg);
    assert(!write_file(config_path, "# comment only\n"));
    rejected(&cfg);
    put_config("");
    deny_open = config_path;
    rejected(&cfg);
    deny_open = NULL;
    const char *bad[] = {"MAX_TURNS=12x", "MAX_TURNS=-1", "MAX_TURNS=1001",
        "CONTEXT_K=999999999999999999999999", "PROMPT_AT=NaN", "ARCHIVE_AT=inf",
        "PROMPT_AT=0.5abc", "PROMPT_AT=1e-999",
        /* 9.1.31（F4）：0.70 在 CLEAN_AT=0.95 下已经合法，换成真超上限的 0.96 */
        "PROMPT_AT=0.96", "ARCHIVE_AT=3",
        "AUTO_ALLOW=invalid", "API_KEY=", "WORKSPACE=./absent", "broken line"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        put_config(bad[i]);
        rejected(&cfg);
    }
    /* 9.1.13：ENDPOINT 末尾是 /v1 时要自动补 /chat/completions；
       补不下（会超过 endpoint[512]）整条配置判无效，不许截出半个 URL。 */
    {
        char big_endpoint[520];
        int n = snprintf(big_endpoint, sizeof(big_endpoint), "ENDPOINT=https://");
        for (int i = 0; i < 490; i++) big_endpoint[n++] = 'a';
        n += snprintf(big_endpoint + n, sizeof(big_endpoint) - (size_t)n, "/v1\n");
        assert(n > 0 && (size_t)n < sizeof(big_endpoint));
        put_config(big_endpoint);
        rejected(&cfg);
    }
    /* 补得下的照旧自动补全 */
    put_config("ENDPOINT=https://offline.invalid/v1\n");
    assert(config_reload(&cfg) == 0);
    assert(strstr(cfg.endpoint, "/v1/chat/completions") != NULL);
    put_config("MAX_TURNS=22\nAUTO_ALLOW=on\n");
    assert(!unlink(policy_path));
    rejected(&cfg);
    assert(!write_file(policy_path, "# empty\n"));
    rejected(&cfg);
    FILE *f = fopen(policy_path, "w");
    assert(f);
    for (int i = 0; i < 24; i++) assert(fprintf(f, "new-rule-%02d\n", i) > 0);
    assert(!fclose(f));
    deny_open = "./配置/危险命令.txt";
    rejected(&cfg);
#ifdef TEST_SESSION
    verify_notice(&cfg);
#endif
    deny_open = NULL;
    for (int i = 1; i <= 2; i++) {
        fail_growth = i;
        rejected(&cfg);
        assert(fail_growth == 0);
    }
    fail_copy = 18;
    rejected(&cfg);
    assert(fail_copy == 0);
    assert(!config_reload(&cfg));
    assert(cfg.max_turns == 22 && cfg.auto_allow && cfg.dangerous_count == 24);
    assert(config_is_dangerous(&cfg, "new-rule-23") && !config_is_dangerous(&cfg, "prior-rule"));
    assert(!mkdir_p("other"));
    assert(!write_file(config_path, "API_KEY='new # key'\nWORKSPACE=other\nKEEP_TURNS=2 # min\n"));
    assert(config_reload_session(&cfg) == -2);
    assert(!strcmp(cfg.workspace, ".") && cfg.max_turns == 22 && cfg.dangerous_count == 24);
    assert(config_reload(&cfg) == 1);
    assert(cfg.keep_turns == 2 && cfg.max_turns == 50 && cfg.dangerous_count == 0);
    assert(!strcmp(cfg.api_key, "new # key") && config_is_dangerous(&cfg, "reboot"));
    config_free(&cfg);
}

static void test_skills_commands(void) {
    Config cfg;
    config_init(&cfg);
    strcpy(cfg.workspace, ".");
    assert(!mkdir_p("skills"));
    FILE *f = fopen("skills/a.md", "w");
    assert(f && fputs("<!-- 版权 -->\n<!-- 描述：中文:保留 -->\n", f) >= 0);
    assert(fseek(f, 32 * 1024 * 1024, SEEK_SET) == 0 && fputc('x', f) != EOF && !fclose(f));
    assert(!write_file("skills/b.md", "<!-- 描述 -->\n正文: 不应收录\n"));
    f = fopen("skills/c.md", "w");
    assert(f && fputs("<!-- 描述: ", f) >= 0);
    for (int i = 0; i < 70; i++) assert(fputs("中", f) >= 0);
    assert(fputs(" -->\n", f) >= 0 && !fclose(f));
    read_bound = 4096;
    char *index = skills_read_index(&cfg);
    assert(index && counted_reads == 3);
    assert(strstr(index, "a：中文:保留（正文") && strstr(index, "b：（没写描述）"));
    char *c = strstr(index, "c：");
    assert(c && strstr(c, "（正文") - (c + strlen("c：")) == 198);
    char *clean = utf8_清洗(index);
    assert(clean && !strcmp(clean, index));
    free(index); free(clean);
    read_bound = 12000;
    counted_reads = 0;
    char *body = skills_read_all(&cfg);
    assert(body && strstr(body, "已超出长度上限") && counted_reads == 1);
    free(body);
    read_bound = 0;
    assert(!write_file("配置/命令.txt", "/pipes | 测试 | 提示词 | 甲 || 乙 | 丙|\n/short|简短|内置\n"));
    commands_load(&cfg);
    const Command *pipes = commands_find("pipes");
    assert(pipes && !strcmp(pipes->arg, "甲 || 乙 | 丙|"));
    const Command *short_cmd = commands_find("short");
    assert(short_cmd && !short_cmd->arg[0]);
    config_free(&cfg);
}

int main(void) {
    assert(!mkdir_p("配置"));
    test_config();
    test_skills_commands();
    puts("config, policy allocation failures, skill read bounds, UTF-8 and command arguments: passed");
    return 0;
}
