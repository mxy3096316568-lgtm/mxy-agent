/* Offline cancellation, final-target approval, plugin and capture probes. */
#define _GNU_SOURCE
#include "core.h"
#include "tools.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int asks, decision;
static int confirm(const char *name, const char *detail, void *unused) {
    (void)unused;
    assert(!strcmp(name, "fixture"));
    assert(strstr(detail, "other") && strstr(detail, "business"));
    asks++;
    return decision;
}
static void cancel_tick(void) { g_llm_abort = 1; }
static char *run(Session *session, const char *name, const char *json) {
    cJSON *args = cJSON_Parse(json);
    assert(args);
    char *result = execute_tool(session, name, args);
    cJSON_Delete(args);
    assert(result);
    return result;
}
int main(int argc, char **argv) {
    assert(argc == 3);
    const char *view = "cd 03-临时/mxy-metrics-rbm2g923 && sed -n '425,470p' src/llm.c";
    assert(command_is_readonly(view) && !kernel_lock_hit(view));
    assert(command_is_readonly("awk '{print $1}' src/core.c"));
    assert(command_is_readonly("find src/core.c -type f"));
    assert(command_is_readonly("sort src/core.c"));
    assert(command_is_readonly("uniq src/core.c"));
    assert(command_is_readonly("cut -c1-20 src/core.c"));
    assert(kernel_lock_hit("sed -i '1d' 'src/core.c'"));
    assert(kernel_lock_hit("sort -o src/core.c input"));
    assert(kernel_lock_hit("python3 -c 'print(open(\"src/core.c\").read())'"));
    Config cfg;
    config_init(&cfg);
    snprintf(cfg.workspace, sizeof(cfg.workspace), "%s", argv[1]);
    snprintf(cfg.curl, sizeof(cfg.curl), "%s", argv[2]);
    strcpy(cfg.api_key, "FAKE_ONLY");
    strcpy(cfg.endpoint, "https://offline.invalid/v1/chat/completions");
    cfg.auto_allow = 0;
    tools_load_plugins(&cfg);
    Session s = { .cfg = &cfg };
    const char *args = "{\"name\":\"other\",\"value\":\"business\"}";
    const char *wrapped = "{\"name\":\"fixture\",\"args\":{\"name\":\"other\",\"value\":\"business\"}}";
    setenv("MXY_PLUGIN_ARGS", "parent-only", 1);
    char *out = run(&s, "fixture", args);
    assert(strstr(out, "确认") && !strstr(out, "FIXTURE_OK")); free(out);
    s.cb.confirm = confirm;
    for (int entry = 0; entry < 2; entry++) {
        for (decision = -1; decision <= 1; decision++) {
            out = run(&s, entry ? "调用工具" : "fixture", entry ? wrapped : args);
            assert((strstr(out, "FIXTURE_OK") != NULL) == (decision == 1));
            if (decision == 1) assert(strstr(out, args));
            free(out);
        }
    }
    assert(asks == 6 && !strcmp(getenv("MXY_PLUGIN_ARGS"), "parent-only"));
    cfg.auto_allow = 1;
    out = run(&s, "执行命令", "{\"command\":\"python3 -c 'import sys; sys.stdout.write(chr(97)*5242880); sys.exit(7)'\"}");
    assert(strstr(out, "退出码 7") && strstr(out, "已截断") && strlen(out) < 4194500); free(out);
    out = run(&s, "执行命令", "{\"command\":\"sleep 8\",\"timeout\":1}");
    assert(strstr(out, "超时")); free(out);
    cJSON *old = cJSON_Parse("[{\"role\":\"assistant\",\"时间戳\":123,\"content\":null,\"tool_calls\":["
        "{\"id\":\"old-call\",\"type\":\"function\",\"function\":{\"name\":\"已卸载的插件\","
        "\"arguments\":\"{ \\\"name\\\": \\\"老插件\\\" }\"}}]},"
        "{\"role\":\"tool\",\"tool_call_id\":\"old-call\",\"content\":\"老插件\"}]");
    cJSON *original = cJSON_Duplicate(old, 1);
    assert(original);
    for (int stale = 0; stale <= 1; stale++) {
        setenv("FIXTURE_MODE", stale ? "old-response" : "old-history", 1);
        LLMResult history;
        int rc = llm_chat(&cfg, old, NULL, NULL, NULL, NULL, &history);
        /* 8.4.44 起：模型回了一个不在工具表里的名字，只把那条标 invalid（执行阶段
           补一条说明性结果），不再整批失败。历史（old-history）照旧直接成功。 */
        assert(rc == 0);
        assert(stale ? (history.call_count == 1 && history.calls[0].invalid)
                     : history.call_count == 0);
        assert(cJSON_Compare(old, original, 1));
        llm_result_free(&history);
    }
    cJSON_Delete(original);
    cJSON_Delete(old);
    setenv("FIXTURE_MODE", "cancel", 1);
    g_llm_tick = cancel_tick;
    out = run(&s, "执行命令", "{\"command\":\"sleep 8\"}");
    assert(strstr(out, "已中断") && g_llm_abort); free(out);
    cJSON *messages = cJSON_CreateArray();
    LLMResult result;
    int rc = llm_chat(&cfg, messages, NULL, NULL, NULL, NULL, &result);
    assert(rc == LLM_CANCELLED && strstr(result.error, "中断"));
    llm_result_free(&result);
    cJSON_Delete(messages);
    config_free(&cfg);
    puts("OK final-target approval, plugin environment/identity, 5 MiB drain, timeout, cancellation");
    return 0;
}
