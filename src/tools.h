/*
 * tools.h —— 内置工具
 *
 * 工具定义是数据，执行是函数。所有工具签名统一：
 *   参数是 cJSON 对象，返回新分配的字符串（调用方 free）。
 */
#ifndef MXY_TOOLS_H
#define MXY_TOOLS_H

#include "cJSON.h"
#include "config.h"

typedef struct Tool Tool;

struct Tool {
    const char *name;          /* 工具名（中文） */
    const char *description;   /* 给模型看的说明 */
    const char *params_json;   /* 参数 JSON Schema */
    int  side_effect;          /* 1 = 执行前要确认 */
    /* 返回新分配的字符串 */
    char *(*run)(const Config *cfg, cJSON *args, void *ctx);
};

/* 内置工具表 */
extern const Tool g_tools[];
extern const int  g_tool_count;

/* 按名字找工具，找不到返回 NULL */
const Tool *tool_find(const char *name);
char *tool_run_selected(const Tool *tool, const Config *cfg, cJSON *args, void *ctx);
/* 预检最终目标、对象参数及 schema 声明的必填字段和基本类型。 */
int tool_validate(const char *name, cJSON *args);

/* 扫工作区 plugins 下每个子目录的 plugin.json，注册成工具（启动时调一次） */
void tools_load_plugins(const Config *cfg);
int  tools_plugin_count(void);

/* 9.1.32：name 是插件工具吗？是就把它的命令抄进 out（out 可为 NULL）。
 * 返回 1 = 是插件，0 = 不是。防注入闸靠这个给插件补上安全检查。 */
int tools_plugin_cmd(const char *name, char *out, size_t n);

/* 生成给模型的工具定义数组（调用方 cJSON_Delete） */
cJSON *tool_definitions(void);

/* 取参数里的字符串，没有返回 def */
const char *arg_str(cJSON *args, const char *key, const char *def);
int   arg_int(cJSON *args, const char *key, int def);
int   arg_bool(cJSON *args, const char *key, int def);

/* 校验路径在工作区内，越界返回 NULL 并写 err。成功返回规范化后的路径（新分配） */
char *safe_path(const Config *cfg, const char *path, char *err, size_t errlen);

/* 把规范化路径换回配置里的工作区写法（/sdcard/...），只用于显示 */
void path_for_show(const Config *cfg, const char *abs, char *out, size_t n);

/* 纯只读命令判定：ls/cat/grep/echo… 且没有写到保护路径 */
int command_is_readonly(const char *cmd);
int 点名路径写入(const char *s);   /* 9.1.5：命令往规则/技能/钩子写东西 */

/* 内核保护命中判定：写动作 + 碰到程序本体 */
int kernel_lock_hit(const char *cmd);

#endif
