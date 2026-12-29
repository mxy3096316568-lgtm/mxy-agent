#include "../src/kits.h"
#include "../src/mcp.h"
#include "../src/util.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *url = "http://fixture.invalid/mcp";

static void check_list(const char *endpoint) {
    char err[256] = {0};
    cJSON *tools = mcp_list_tools(endpoint, 2, err, sizeof(err));
    if (!tools) fprintf(stderr, "list failed: %s\n", err);
    assert(cJSON_GetArraySize(tools) == 2);
    cJSON *first = cJSON_GetArrayItem(tools, 0), *second = cJSON_GetArrayItem(tools, 1);
    assert(!strcmp(cJSON_GetObjectItem(first, "name")->valuestring, "echo"));
    assert(!strcmp(cJSON_GetObjectItem(second, "name")->valuestring, "time"));
    cJSON_Delete(tools);
}

int main(int argc, char **argv) {
    assert(argc == 3);
    assert(getenv("TEST_CURL"));
    find_curl(getenv("TEST_CURL")); /* pin fixture; never fall back to a network client */
    const char *mode = argv[1];
    Config cfg = {0};
    snprintf(cfg.workspace, sizeof(cfg.workspace), "%s", argv[2]);
    char *msg = NULL;
    if (!strcmp(mode, "success")) {
        check_list(url);
        check_list("http://second.invalid/mcp");
        int failed = 1;
        msg = mcp_call_tool_status(url, 2, "echo", NULL, NULL, &failed);
        assert(!failed && !strcmp(msg, "调用失败：a data: literal"));
    } else if (!strcmp(mode, "expired")) {
        check_list(url);
        int failed = 0;
        msg = mcp_call_tool_status(url, 2, "echo", NULL, NULL, &failed);
        assert(failed && strstr(msg, "404"));
        check_list(url);
    } else if (!strcmp(mode, "kits")) {
        kits_scan(&cfg);
        kits_load_default(&cfg);
        assert(kits_has_tool(&cfg, "output"));
        assert(kits_has_tool(&cfg, "legacy"));
        assert(!kits_has_tool(&cfg, "echo"));
        assert(!kits_enable(&cfg, "bad", &msg) && strstr(msg, "HTTP"));
        free(msg);
        msg = kits_run_tool(&cfg, "output", NULL);
        assert(strlen(msg) < 30100 && strstr(msg, "已截断"));
        assert(msg[29999] == '\n'); /* first byte of a split three-byte character removed */
        free(msg);
        assert(kits_disable(&cfg, "output", &msg));
        free(msg);
        assert(!kits_has_tool(&cfg, "output"));
        assert(kits_tool_schema("output") == NULL);
        kits_shutdown();
        kits_scan(&cfg);
        kits_load_default(&cfg);
        assert(!kits_has_tool(&cfg, "output"));
        assert(kits_has_tool(&cfg, "legacy"));
        assert(kits_enable(&cfg, "output", &msg));
        free(msg);
        assert(kits_has_tool(&cfg, "output"));
        assert(!kits_enable(&cfg, "remote", &msg));
        free(msg);
        assert(!kits_has_tool(&cfg, "echo"));
        sleep(4);
        assert(kits_has_tool(&cfg, "echo"));
        msg = kits_run_tool(&cfg, "echo", NULL);
        assert(!strcmp(msg, "调用失败：a data: literal"));
        free(msg);
        assert(kits_has_tool(&cfg, "echo"));
        assert(kits_disable(&cfg, "remote", &msg));
        assert(!kits_has_tool(&cfg, "echo"));
    } else {
        char err[256] = {0};
        assert(!mcp_list_tools(url, 2, err, sizeof(err)) && err[0]);
    }
    free(msg);
    kits_shutdown();
    return 0;
}
