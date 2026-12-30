/*
 * llm.h —— 模型接口
 *
 * 用 curl 发请求（不链接 libcurl，减少依赖），读 SSE 流逐行解析。
 * 支持：流式、思考内容、工具调用、用量统计。
 */
#ifndef MXY_LLM_H
#define MXY_LLM_H

#include "cJSON.h"
#include "config.h"
#include "util.h"

/* 一次工具调用 */
typedef struct {
    int    index;
    char  *id;
    char  *name;
    StrBuf arguments;      /* 分片到达，要拼起来 */
    cJSON *args;           /* 完整批次校验后解析的参数，由结果对象持有 */
    int    invalid;        /* 1 = 工具名不在本次请求表里，执行阶段跳过该条（8.4.44） */
} ToolCall;

/* 一次请求的结果 */
typedef struct {
    StrBuf    thinking;    /* 思考全文 */
    StrBuf    content;     /* 正文全文 */

    ToolCall *calls;
    int       call_count;
    int       call_cap;

    int    input_tokens;
    int    output_tokens;
    int    cached_tokens;
    int    reasoning_tokens;   /* 思考 token（服务端回了才有） */
    int    input_tokens_known, output_tokens_known, cached_tokens_known, reasoning_tokens_known;
    int    first_token_seen;

    double first_token_sec;   /* 首字耗时 */
    double total_sec;         /* 总耗时 */

    char   error[512];        /* 非空表示失败 */
    int    curl_code;         /* curl 退出码，0 = 没有 */
    int    http_code;         /* HTTP 状态码，0 = 没有 */
} LLMResult;

void llm_result_init(LLMResult *r);
void llm_result_free(LLMResult *r);

enum { LLM_OK = 0, LLM_FAILED = -1, LLM_CANCELLED = -2 };

/* 用与聊天请求相同的认证头发起最小非流式诊断，输出原始响应。 */
int llm_diagnose(const Config *cfg);

/* 中断标志：置 1 时停止读取 */
extern volatile int g_llm_abort;
/* 0=无 1=用户按 ESC/Ctrl+C 2=因插话而主动中断 */
extern volatile int g_llm_abort_reason;

/*
 * 请求进行中的“心跳”回调：界面层把它设成 ui_tick。
 * llm 的 select 每 200ms 超时一次，就调它一下，
 * 这样软键盘收起/弹出时能立刻重排，不用等模型回完。
 */
extern void (*g_llm_tick)(void);

/* 请求进行中收到的普通按键（插话）交给界面处理 */
extern void (*g_ui_key)(unsigned char);

/*
 * 请求进行中从键盘读一个“按键单元”（会自己把方向键整串读掉）。
 * 返回 0 = 用户按了 ESC/Ctrl+C，要中断；1 = 已处理，继续。
 */
extern int (*g_ui_key_unit)(void);

/*
 * 发一次请求。
 *
 * messages 和 tools 是 cJSON 数组，调用方保留所有权。
 * on_thinking / on_content 可以为 NULL；每收到一段就回调一次，用于界面实时显示。
 * 返回 0 成功，非 0 失败（error 里有原因）。
 */
int llm_chat(const Config *cfg,
             cJSON *messages,
             cJSON *tools,
             void (*on_thinking)(const char *frag, void *ud),
             void (*on_content)(const char *frag, void *ud),
             void *userdata,
             LLMResult *out);

#endif
