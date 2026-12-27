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

typedef struct Session Session;

/* 输入预算为配置上限与窗口扣除输出预留后的较小值。 */
int compress_input_budget(const Config *cfg);

/* 粗估 token：只数真会发出去的部分 —— 折卡 + messages[from..末尾)。
 * from = 0、card = NULL 等于数整段历史。 */
int compress_estimate_tokens(cJSON *messages, int from, const char *card);

/* 一条消息里所有 tool_calls 的工具名（字符串数组，调用方 cJSON_Delete）；没有返回 NULL */
cJSON *tool_call_names(cJSON *m);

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

/* ============================================================
 * 游标式大折（9.0.11）
 * ============================================================ */

/* 折卡 token 估算的分母自适应（初始 3.0，用真实 input_tokens 校准，夹 [3,12]） */
void compress_calibrate(int est, int p_in);

/* 把 messages[0..cut) 折成文本追加到 s->折卡 末尾，s->折到 = cut。返回 1 表示折了 */
int compress_fold_cursor(Session *s, int cut);

/* 拼请求：折卡（作 role=user 的 messages[0]）+ messages[折到..末尾) 原样引用。返回 0 失败 */
int compress_render_messages(Session *s, cJSON *req);

#endif
