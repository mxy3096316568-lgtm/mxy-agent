#define _GNU_SOURCE
#include "../src/core.h"
#include "../src/compress.h"
#include "../src/memory.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Fail on the selected file only. First really write a partial prefix,
 * then simulate ENOSPC on the next write to that same descriptor. */
static const char *short_target, *rename_target, *prompt_tail;
static int partial_fd = -1, partial_started, dup_index, dup_count;
static int alloc_index, alloc_count;
static const char *reply = "offline summary of the archived conversation";
static void *fault_alloc(size_t n) {
    if (alloc_index && ++alloc_count == alloc_index) return NULL;
    return malloc(n);
}
int __real_mkstemp(char *name);
int __wrap_mkstemp(char *name) {
    int match = short_target && strstr(name, short_target);
    int fd = __real_mkstemp(name);
    if (match && fd >= 0) { partial_fd = fd; partial_started = 0; }
    return fd;
}
ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *buf, size_t len) {
    if (partial_fd != fd) return __real_write(fd, buf, len);
    if (!partial_started++) return __real_write(fd, buf, len / 2);
    partial_fd = -1;
    errno = ENOSPC;
    return -1;
}
int __real_rename(const char *, const char *);
int __wrap_rename(const char *src, const char *dst) {
    if (rename_target && strstr(dst, rename_target)) { errno = EIO; return -1; }
    return __real_rename(src, dst);
}
cJSON *__real_cJSON_Duplicate(const cJSON *, cJSON_bool);
cJSON *__wrap_cJSON_Duplicate(const cJSON *obj, cJSON_bool recurse) {
    if (dup_index && ++dup_count == dup_index) return NULL;
    return __real_cJSON_Duplicate(obj, recurse);
}
int __wrap_llm_chat(const Config *cfg, cJSON *messages, cJSON *tools,
                    void (*think)(const char *, void *), void (*text)(const char *, void *),
                    void *ud, LLMResult *out) {
    (void)cfg; (void)tools; (void)think; (void)text; (void)ud;
    cJSON *last = cJSON_GetArrayItem(messages, cJSON_GetArraySize(messages) - 1);
    if (prompt_tail) assert(strstr(cJSON_GetStringValue(cJSON_GetObjectItem(last, "content")), prompt_tail));
    llm_result_init(out);
    sb_append(&out->content, reply);
    return 0;
}
static void assert_file(const char *path, const char *expected) {
    size_t len;
    char *bytes = read_file(path, &len);
    assert(bytes && len == strlen(expected) && !memcmp(bytes, expected, len));
    free(bytes);
}
static void add_message(Session *s, const char *role, const char *text) {
    cJSON *msg = cJSON_CreateObject();
    assert(cJSON_AddStringToObject(msg, "role", role));
    assert(cJSON_AddStringToObject(msg, "content", text));
    assert(cJSON_AddItemToArray(s->messages, msg));
}
static void check_original(Session *s, const char *before, const char *path) {
    assert(cJSON_GetArraySize(s->messages) == 12);
    assert_file(path, before);
    Session *other = session_new(s->cfg, (SessionCallbacks){0});
    assert(session_load(other, s->sid) == 0);
    assert(cJSON_Compare(other->messages, s->messages, 1));
    session_free(other);
}
static void test_switch(Session *s, const char *path, const char *before) {
    const char *bad[] = {"{}", "{\"消息\":[null]}", "{\"消息\":[{\"role\":\"user\"}]}",
                         "{\"消息\":[]}trailing", "{\"消息\":[],\"会话号\":\"wrong\"}"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        assert(write_file(".会话/B.json", bad[i]) == 0);
        assert(session_load(s, "B") != 0 && !strcmp(s->sid, "A"));
        assert_file(".会话/B.json", bad[i]);
        check_original(s, before, path);
    }
    const char *repair = "{\"消息\":[{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"x\",\"function\":{\"name\":\"test\",\"arguments\":\"{}\"}}]}]}";
    assert(write_file(".会话/B.json", repair) == 0);
    rename_target = "B.json";
    assert(session_load(s, "B") != 0 && !strcmp(s->sid, "A"));
    rename_target = NULL;
    assert_file(".会话/B.json", repair);
    check_original(s, before, path);
    const char *valid = "{\"标题\":\"B title\",\"消息\":[{\"role\":\"user\",\"content\":\"B history\"}]}";
    assert(write_file(".会话/B.json", valid) == 0);
    cJSON_Hooks hooks = {.malloc_fn = fault_alloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    s->上次归档消息数 = 100;
    s->上下文tokens = 80000;
    int indexed;
    for (indexed = 1; indexed < 1000; indexed++) {
        alloc_index = indexed; alloc_count = 0;
        int rc = session_load(s, "B");
        alloc_index = 0;
        assert_file(".会话/B.json", valid);
        assert_file(path, before);
        if (rc == 0) break;
        assert(!strcmp(s->sid, "A") && cJSON_GetArraySize(s->messages) == 12);
        assert(s->上次归档消息数 == 100 && s->上下文tokens == 80000);
    }
    cJSON_InitHooks(NULL);
    assert(indexed > 1 && indexed < 1000);
    assert(!strcmp(s->sid, "B") && !strcmp(s->title, "B title") && s->已用轮数 == 1);
    assert(!s->上次归档消息数 && !s->上下文tokens && cJSON_GetArraySize(s->messages) == 1);
    assert(session_load(s, "A") == 0);
    dup_index = 1; dup_count = 0;
    assert(session_save(s) != 0);
    dup_index = 0;
    check_original(s, before, path);
    puts("history switch, repair commit and save-copy failures: passed");
}
static void test_archive(Session *s, const char *path, const char *before) {
    /* Every individual message duplicate, followed by the final save duplicate. */
    for (int i = 1; i <= 13; i++) {
        dup_index = i; dup_count = 0;
        assert(!session_archive(s, NULL));
        dup_index = 0;
        check_original(s, before, path);
    }
    const char *writes[] = {"-摘要.md.tmp.", "原文/A-0001.json.tmp.", "A.json.tmp."};
    const char *replaces[] = {"-摘要.md", "原文/A-0001.json", "/A.json"};
    for (int i = 0; i < 3; i++) {
        short_target = writes[i];
        assert(!session_archive(s, NULL) && partial_started >= 2);
        short_target = NULL;
        check_original(s, before, path);
        rename_target = replaces[i];
        assert(!session_archive(s, NULL));
        rename_target = NULL;
        check_original(s, before, path);
    }
    cJSON *original = cJSON_Duplicate(s->messages, 1);
    assert(session_archive(s, NULL));
    assert(cJSON_GetArraySize(s->messages) == 5);
    assert(session_load(s, "A") == 0 && cJSON_GetArraySize(s->messages) == 5);
    char *raw = read_file(".会话/原文/A-0001.json", NULL);
    cJSON *arr = cJSON_Parse(raw);
    assert(cJSON_GetArraySize(arr) == 8);
    for (int i = 0; i < 8; i++) assert(cJSON_Compare(cJSON_GetArrayItem(arr, i), cJSON_GetArrayItem(original, i), 1));
    cJSON_Delete(arr); free(raw);
    cJSON *args = cJSON_Parse("{\"action\":\"decompress\",\"id\":1}");
    char *out = execute_tool(s, "上下文管理", args);
    assert(out && strstr(out, "已恢复"));
    free(out); cJSON_Delete(args);
    assert(session_load(s, "A") == 0 && cJSON_Compare(original, s->messages, 1));
    cJSON_Delete(original);
    puts("archive split, short writes, atomic replacements, reopen and restore: passed");
}
static void test_handoff(Session *s) {
    const char *path = "05-交接/AGENTS.md", *backup = "05-交接/AGENTS.md.bak";
    char old[8500];
    memset(old, 'a', 8000); strcpy(old + 8000, "<required-handoff-tail>");
    assert(write_file(path, old) == 0);
    prompt_tail = "<required-handoff-tail>";
    short_target = "AGENTS.md.tmp.";
    assert(!handoff_update(s));
    short_target = NULL;
    assert_file(path, old);
    short_target = "AGENTS.md.bak.tmp.";
    assert(!handoff_update(s));
    short_target = NULL;
    assert_file(path, old);
    rename_target = "/AGENTS.md";
    assert(!handoff_update(s));
    rename_target = NULL;
    assert_file(path, old);
    assert(handoff_update(s));
    prompt_tail = NULL;
    assert_file(path, reply); assert_file(backup, old);
    assert(memory_replace_handoff(s->cfg, old, "stale handoff update from another writer") != 0);
    assert_file(path, reply); assert_file(backup, old);
    puts("full handoff prompt, partial writes, retained prior version and stale draft: passed");
}
static void test_concurrent(Session *s, const char *path) {
    int start[2]; assert(pipe(start) == 0);
    pid_t p[2];
    for (int i = 0; i < 2; i++) {
        p[i] = fork(); assert(p[i] >= 0);
        if (p[i] == 0) {
            close(start[1]); char c;
            assert(read(start[0], &c, 1) == 1);
            add_message(s, "user", i ? "child-1" : "child-0");
            _exit(session_save(s) != 0);
        }
    }
    close(start[0]); assert(write(start[1], "ok", 2) == 2); close(start[1]);
    for (int i = 0; i < 2; i++) {
        int status;
        assert(waitpid(p[i], &status, 0) == p[i] && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    char *current = read_file(path, NULL); assert(current);
    const char *other = strstr(current, "child-0") ? "child-1" : "child-0";
    assert(strstr(current, "child-0") || strstr(current, "child-1"));
    DIR *d = opendir(".会话"); assert(d);
    struct dirent *e; int found = 0;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "A.json.external-", strlen("A.json.external-"))) continue;
        char name[512]; snprintf(name, sizeof(name), ".会话/%s", e->d_name);
        char *backup = read_file(name, NULL); assert(backup);
        found += strstr(backup, other) != NULL; free(backup);
    }
    closedir(d); assert(found == 1);
    short_target = "A.json.external-";
    assert(session_save(s) != 0);
    short_target = NULL;
    assert_file(path, current); free(current);
    puts("forked simultaneous saves and failed conflict backup: passed");
}
int main(int argc, char **argv) {
    assert(argc == 2 && chdir(argv[1]) == 0);
    Config cfg; config_init(&cfg);
    assert(getcwd(cfg.workspace, sizeof(cfg.workspace)));
    assert(compress_input_budget(&cfg) == 122880);
    assert((int)(cfg.archive_at * compress_input_budget(&cfg)) == 98304);
    cfg.context_k = 8;
    assert(compress_input_budget(&cfg) == 7168);
    cfg.context_budget = 2000;
    assert(compress_input_budget(&cfg) == 2000);
    cfg.keep_turns = 2;
    Session *s = session_new(&cfg, (SessionCallbacks){0}); assert(s);
    strcpy(s->sid, "A");
    for (int i = 0; i < 6; i++) {
        char text[64]; snprintf(text, sizeof(text), "user #%d", i);
        add_message(s, "user", text); add_message(s, "assistant", "reply");
    }
    const char *path = ".会话/A.json";
    assert(session_save(s) == 0);
    char *before = read_file(path, NULL); assert(before);
    test_switch(s, path, before);
    /* Probe every cJSON allocation in the split until the entire split succeeds. */
    cJSON_Hooks hooks = {.malloc_fn = fault_alloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    int indexed;
    for (indexed = 1; indexed < 1000; indexed++) {
        cJSON *old = NULL, *keep = NULL; int cut = 0;
        alloc_index = indexed; alloc_count = 0;
        int rc = compress_split(s->messages, 2, &old, &keep, &cut);
        alloc_index = 0;
        if (rc) { assert(cut == 8); cJSON_Delete(old); cJSON_Delete(keep); break; }
        assert(!old && !keep && !cut);
        check_original(s, before, path);
    }
    assert(indexed > 10 && indexed < 1000);
    cJSON_InitHooks(NULL);
    test_archive(s, path, before); free(before);
    test_handoff(s);
    /* The normal send path must keep its in-memory input across failed switches. */
    rename_target = "/A.json";
    assert(session_send(s, "unsaved draft fixture") != 0 && s->保存待重试);
    assert(session_reset(s) != 0 && session_load(s, "B") != 0 && !strcmp(s->sid, "A"));
    rename_target = NULL;
    assert(session_save(s) == 0 && !s->保存待重试);
    assert(session_load(s, "A") == 0);
    cJSON *last = cJSON_GetArrayItem(s->messages, cJSON_GetArraySize(s->messages) - 1);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(last, "content")), "unsaved draft fixture"));
    test_concurrent(s, path);
    char *latest = read_file(path, NULL); assert(latest);
    cJSON_InitHooks(&hooks);
    alloc_index = 1; alloc_count = 0;
    cJSON *active = s->messages;
    assert(session_reset(s) != 0);
    alloc_index = 0;
    cJSON_InitHooks(NULL);
    assert(s->messages == active && !strcmp(s->sid, "A"));
    assert(session_reset(s) == 0 && cJSON_GetArraySize(s->messages) == 0);
    assert(strcmp(s->sid, "A") && !s->文件版本.st_mode);
    strcpy(s->sid, "A");
    assert(session_save(s) != 0);
    assert_file(path, latest); free(latest);
    puts("reset allocation failure and forced ID collision: passed");
    session_free(s); config_free(&cfg);
    printf("budget and %d split-allocation failure points: passed\n", indexed - 1);
    return 0;
}
