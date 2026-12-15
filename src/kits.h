/*
 * kits.h —— 工具包
 *
 * 对应项目表第一章和 5.5。
 *
 * 工具包 = 工作区/工具包/<名字>/ 下一个目录，含：
 *   说明书.md   frontmatter（名称/一句话/默认启用）+ 正文
 *   配置.json   类型/地址/分组等
 *
 * 系统提示词里只放索引（每个包一行），具体工具等启用后才加载。
 */
#ifndef MXY_KITS_H
#define MXY_KITS_H

#include "cJSON.h"
#include "config.h"

/* 扫描目录，重建索引。已启用的保持启用 */
void kits_scan(const Config *cfg);

/* 加载用户已启用以及没有显式停用的默认包。瞬时失败会在退避后按需重试。 */
void kits_load_default(const Config *cfg);

/* 索引文本（进系统提示词，新分配） */
char *kits_index_text(const Config *cfg);

/* 列表文本（给人看，新分配） */
char *kits_list_text(const Config *cfg);

/* 启用/停用。成功返回 1，msg 是新分配的说明（调用方 free） */
int kits_enable(const Config *cfg, const char *name, char **msg);
int kits_disable(const Config *cfg, const char *name, char **msg);

/* 这个工具是不是某个已启用工具包提供的 */
int kits_has_tool(const Config *cfg, const char *tool_name);

/* 执行工具包提供的工具，返回新分配的字符串 */
char *kits_run_tool(const Config *cfg, const char *tool_name, cJSON *args);

/* 取某个工具包的单个工具 schema（新分配 JSON 文本），没有返回 NULL */
char *kits_tool_schema(const char *tool_name);

/* 所有已启用包的工具定义（新分配数组） */
cJSON *kits_tool_definitions(const Config *cfg);

/* 清理（退出时） */
void kits_shutdown(void);

#endif
