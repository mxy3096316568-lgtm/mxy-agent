/*
 * mcp.h —— MCP 客户端
 *
 * 对应项目表第二章。
 *
 * 只做 http 传输（POST JSON-RPC），不链接 libcurl，用 curl 子进程。
 *
 * 已实测：
 *   MT 管理器 http://127.0.0.1:8787/mcp  协议 2025-03-26  57 个工具
 *
 * ⚠️ 参数补全：required 里的字段必须全给，空值也要给。
 */
#ifndef MXY_MCP_H
#define MXY_MCP_H

#include "cJSON.h"

/* 列工具。返回 tools 数组（调用方 cJSON_Delete），失败 NULL 并写 err */
cJSON *mcp_list_tools(const char *url, int timeout, char *err, size_t errlen);

/*
 * 调工具。schema 是该工具的 inputSchema（用来补全 required）。
 * 返回文本结果（新分配），失败返回错误说明也在返回值里。
 */
char *mcp_call_tool(const char *url, int timeout,
                    const char *name, cJSON *args, cJSON *schema);

/* transport_failed 只反映握手、传输和响应封装错误。 */
char *mcp_call_tool_status(const char *url, int timeout, const char *name,
                           cJSON *args, cJSON *schema, int *transport_failed);
void mcp_clear_sessions(void);

#endif
