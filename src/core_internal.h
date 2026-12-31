/*
 * core_internal.h —— core.c / session.c / guard.c 之间的内部接口
 *
 * 9.1.21（批 4-1）把 core.c 按职责拆成三份后，三份文件互相要用对方的函数、
 * 变量和类型，都放在这里。只给这三个 .c 用，别的文件别 include。
 */
#ifndef MXY_CORE_INTERNAL_H
#define MXY_CORE_INTERNAL_H

/* 9.1.31（F1）：pid_t 在 钩子运行 里用到。Termux 的头文件互相传递包含
 * 恰好掩盖了它，Ubuntu clang 直接报 unknown type name 'pid_t'。 */
#include <sys/types.h>

#include "session.h"
#include "core.h"
#include "compress.h"
#include "tools.h"
#include "util.h"

/* ============================================================
 * 工具特性表（9.1.14）
 *
 * 以前同一个工具名在 5 个地方各分一次叉：只读白名单、防注入闸、
 * 确认闸、确认类型、execute_tool 特殊派发 —— 加一个工具要改 5 处。
 * 现在集中成这一张表，四处判定都改成查表；表里每行的取值逐字照抄
 * 改前那些 if/else 分支，不增不减。
 * 表里没有的名字按最保守走：不在只读白名单、不跳确认。
 * ============================================================ */
typedef enum {
    确认_通用 = 0,      /* 落到函数尾部：side_effect 要问，其余也问 */
    确认_不用问,        /* 只读类 / 工具包管理 */
    确认_按技能动作,    /* 管理技能：list 不问，别的问 */
    确认_按手机动作,    /* 手机：notify / clipboard_get / battery 不问 */
    确认_按命令,        /* 执行命令：看 SHELL_CONFIRM 与是否纯只读 */
    确认_按文件开关,    /* 写文件 / 改文件：看 TOOL_CONFIRM */
} 确认类别;

typedef enum {
    派发_普通 = 0,
    派发_工具包管理,
    派发_上下文管理,
} 派发类别;

typedef struct {
    const char *name;
    int      只读;      /* 1 = 只读模式下允许 */
    int      防注入;    /* 1 = 防注入闸要按名字分派 */
    确认类别  确认;
    派发类别  派发;
} 工具特性;

typedef struct {
    pid_t  pid;
    double 开始;
    int    超时毫秒;
    char   事件[32];
} 钩子运行;

typedef struct {
    char 名[64];
    int  次数;
} 工具失败闸;

cJSON *新历史消息(const char *role);
/* HOME 环境变量；没设或为空就返回 NULL（调用方一律要判空） */
const char *家目录(void);
const 工具特性 *工具特性查(const char *name);
extern const char *g_本轮输入;
/*
 * 用量出口：每次请求返回后向 ~/.mxy/usage.log 追加一行 JSON。
 *
 * - 追加式：一轮可能发多次请求，覆盖式只会留下最后一次。
 * - 与钩子无关：mxy -p 也要记账，所以写在请求路径里，不写在钩子里。
 * - 只有服务端真的回了 usage 才写；没回就不编造 token 数。
 * - 超过 10MB 滚动成 usage.log.1，旧的那份直接替换。
 */
void 写用量日志(const Session *s, const LLMResult *r);
extern int g_obs_上次输入;
extern int g_obs_上次缓存;
/* 换会话时清掉上一段的观测量：不清的话新会话第一轮就拿老会话的 p_in
 * 当成自己的输入量，一上来就以为已经 42K，直接触发折叠。 */
void 清空观测状态(void);
void 写压缩观测(Session *s);
/* 把错误归类成枚举，钩子不用解析中文（8.4.26 按审查报告重排）。 */
const char *错误种类(const char *err, int curl码, int http码, int 中断);
/*
 * 把服务端 / curl 的英文报错翻成人话。
 * 认不出来的原样显示，不乱猜；原文一律附在【原始信息】里。
 */
void 错误说人话(const char *err, char *out, size_t n);
void 写审计日志(const char *name, const char *详情, const char *结果);
char *防注入闸(Session *s, const char *name, cJSON *args);
int session_archive_with(Session *s, const char *强调, int keep);
int session_decompress(Session *s, int id, char *err, size_t errlen);
char *session_search_context(Session *s, const char *kw, int limit);
char *session_context_status(Session *s);
void 通知(Session *s, const char *who, const char *text);
/* llm 的回调是 (片段, 用户数据)，这里转给界面，用户数据改回 session */
void 转发思考(const char *frag, void *ud);
/*
 * 修历史：确保每条带 tool_calls 的 assistant 消息后面，
 * 每个调用都有对应的 tool 结果；孤立的 tool 消息删掉。
 *
 * 服务端对“工具批次不完整”是硬报错的（400 interrupts a tool batch），
 * 一旦历史里留下这种断口，之后每条请求都会失败。这里在发送前自愈。
 */
int 修历史(Session *s);
/* 每轮输入预算：优先用绝对 token 预算，0 则退回 CONTEXT_K */
int 预算tokens(const Config *c);
/*
 * 大工具输出落盘：原文写进 03-临时/工具原文/，模型只拿头尾 + 路径。
 * 想省钱又不丢细节，这一招最有效——需要时模型自己「读文件」。
 */
char *落盘大输出(Session *s, const char *name, char *result);
/*
 * 落盘原文的过期清理。
 *
 * 03-临时/工具原文/ 和 03-临时/回复原文/ 只增不减：一个长会话下来上千个文件、
 * 十来兆，越攒越多也不影响功能，但总有一天会把工作区的空间吃掉。
 * 规则：按修改时间留最新的 keep 个，其余删掉 —— 会话里可能还在引用它们，
 * 所以只在开新会话时清，且保底留 keep 个。
 */
void 清落盘原文(const Config *cfg, const char *rel, int keep);
/*
 * 我的长回复落盘：结论留上下文，推导过程进文件。
 *
 * 为什么需要：工具输出早有 SPILL_CHARS 兜着，但 assistant 回复一直是原样进历史。
 * 实测一个长会话里，我自己的话占 41~66% 的体积，比工具输出还多。
 * 压缩时这些内容压不动（都在「最近 N 轮」保留区里），
 * 于是压缩只能砍掉 1~2%，却要付一次缓存重建的钱 —— 纯亏。
 *
 * 现在的做法：超过 REPLY_SPILL_CHARS 就写全文到 03-临时/回复原文/，
 * 历史里留开头一段（结论通常在最前面）+ 文件路径，需要细节时自己读回来。
 */
char *落盘回复(Session *s, const char *content);
/*
 * 工具调用参数落盘（8.4.35）
 *
 * 为什么需要：一个长会话里，我自己写的命令和 Python 代码（tool_calls 的
 * arguments）实测能占到历史体积的 37%——比工具输出还多。这些代码执行完
 * 就再也没用过，但每轮请求都原样重发。
 *
 * 跟落盘回复同一个思路：超门槛就写进 03-临时/参数原文/，历史里留开头 +
 * 文件路径。开头留下是因为失败重试时往往还要看原来的命令长什么样。
 *
 * 返回新字符串（调用方负责 free），不需要落盘时返回 NULL。
 */
char *落盘参数(Session *s, const char *args);
int 像占位参数(const char *argstr);
/* 就地替换一次调用的参数；认不出来什么都不做 */
void 还原占位(Session *s, ToolCall *c);
/* 每加一条消息就落盘一次：聊一半退出也不丢 */
int 存盘(Session *s);
int 合并插话(Session *s, int *失败);
/*
 * 自动起标题：直接取第一条用户消息压成一行，不发额外请求。
 * 旧版会另发一次小请求（不带主提示词），插在主请求之间把前缀缓存打掉。
 */
void 生成标题(Session *s);
/* 把历史里所有图片折成占位。返回改动过的消息条数。 */
int 折叠全部图(cJSON *messages);
/* 工具「看图」附上的图片拼成一条 user 消息接在工具结果后面：
 * tool 消息的 content 只能是字符串，图片塞不进 tool 消息。 */
void 挂工具图片(Session *s);
void 转发正文(const char *frag, void *ud);
/* 开场准备：钩子 / 修历史 / 重读配置 / 注入交接文档 / 加用户消息 / 存盘；返回 <0 表示中止本轮 */
int 开场准备(Session *s, const char *input);

#endif /* MXY_CORE_INTERNAL_H */
