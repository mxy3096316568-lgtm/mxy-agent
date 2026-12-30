#include "../src/tools.h"
#include "../src/util.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 4);
    Config cfg = {0};
    snprintf(cfg.workspace, sizeof(cfg.workspace), "%s", argv[1]);
    snprintf(cfg.config_path, sizeof(cfg.config_path), "%s", argv[2]);
    cfg.max_file_read = 3;

    const Tool *reader = tool_find("读文件");
    assert(reader);
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", "测试.txt");
    char *result = reader->run(&cfg, args, NULL);
    assert(strstr(result, "A\n"));
    assert(strstr(result, "文件太长"));
    assert(strstr(result, "中") == NULL);
    char *clean = utf8_清洗(result);
    assert(strcmp(clean, result) == 0);
    free(clean);
    free(result);
    cJSON_Delete(args);

    /* 9.1.22（批 6-2）：批量读 —— 一个路径不存在，其余照常返回 */
    {
        const Tool *r = tool_find("读文件");
        assert(r);
        cJSON *b = cJSON_CreateObject();
        cJSON *arr = cJSON_CreateArray();
        cJSON_AddItemToArray(arr, cJSON_CreateString("测试.txt"));
        cJSON_AddItemToArray(arr, cJSON_CreateString("不存在的文件.txt"));
        cJSON_AddItemToObject(b, "paths", arr);
        assert(tool_validate("读文件", b));
        char *got = r->run(&cfg, b, NULL);
        assert(strstr(got, "=== 测试.txt ==="));
        assert(strstr(got, "=== 不存在的文件.txt ==="));
        assert(strstr(got, "读不了这个文件"));
        assert(strstr(got, "A\n"));   /* 另一个照样返回 */
        free(got);
        cJSON_Delete(b);
    }

    const Tool *automation = tool_find("自动化");
    assert(automation);
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "action", "add");
    cJSON_AddStringToObject(args, "name", "回归");
    cJSON_AddStringToObject(args, "prompt", argv[3]);
    result = automation->run(&cfg, args, NULL);
    puts(result);
    assert(strstr(result, "已创建并挂上"));
    free(result);
    cJSON_Delete(args);
    return 0;
}
