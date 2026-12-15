/*
 * compress.h —— 上下文压缩
 *
 * 对应项目表 5.7。
 *
 * 两级：
 *   清理：把老年人的工具输出截短，不花钱
 *   归档：把中间的老对话压成摘要，调一次模型
 *
 * 硬性约束（项目表 3.3）：
 *   1. 切分以用户消息为界，tool_calls 和结果必须同段
 *   2. 归档标记 <已归档> ... </已归档>
 *   3. 二次归档合并旧摘要，不叠加标记
 *   4. 已归档片段不再归档
 *   6. 压缩失败不影响对话
 */
#ifndef MXY_COMPRESS_H
#define MXY_COMPRESS_H

#include "cJSON.h"
#include "config.h"

/* 输入预算为配置上限与窗口扣除输出预留后的较小值。 */
int compress_input_budget(const Config *cfg);

/* 粗估 token：中文约 1.5 字/token，混着取 2.5 */
int compress_estimate_tokens(cJSON *messages);
double compress_ratio_messages(cJSON *messages, int limit_tokens);

/*
 * 清理：把较早的工具结果截短。
 * 返回省下的 token 数；messages 原地修改。
 */
/* 只算能省多少 token，不改历史（缓存收益判断用） */
int compress_clean_savings(cJSON *messages, int keep_tools, int max_chars);
int compress_clean_tools(cJSON *messages, int keep_tools, int max_chars);

/*
 * 切分：把消息分成「要归档的」和「要保留的」。
 * 已归档的段落不会被再次归档。
 * 返回 1 表示有待归档内容，0 表示不用压。
 * to_archive 和 keep 是新数组（调用方 cJSON_Delete）。
 */
int compress_split(cJSON *messages, int keep_turns,
                   cJSON **to_archive, cJSON **keep, int *cut);

/* 给候选历史添加摘要，失败时原会话仍可用。 */
int compress_add_marker(cJSON *keep, cJSON *archived, const char *summary,
                        int id, const char *summary_rel, const char *origin_rel);

/* 提取已有摘要（从 <已归档> 标记里），没有返回 NULL */
char *compress_existing_summary(cJSON *messages);

/*
 * 生成摘要提示。policy 来自 配置/压缩.md。
 * 返回新分配的字符串。
 */
char *compress_make_prompt(cJSON *to_archive, const char *existing_summary,
                           const char *policy, int max_chars);

/*
 * 把摘要包成一条消息（带标记），插到最前面，替换掉被归档的部分。
 * messages 会被原地修改。
 */


/* 占位：归档标记 */
#define ARCHIVE_BEGIN "<已归档>"
#define ARCHIVE_END   "</已归档>"

#endif
