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
