/*
 * session.h —— 会话（Session）与会话侧对外接口
 *
 * 为什么单独一个头文件：tools.c / compress.c 只要 Session 结构体和
 * message_text / execute_tool 这些，若它们 include core.h，而 core.c 又
 * include tools.h / compress.h，两组头就互相套住（9.1.21 批 4-2 拆开）。
 * 依赖方向现在是单的：core.c → tools.h / compress.h；tools.c、compress.c → session.h
 */
#ifndef MXY_SESSION_H
#define MXY_SESSION_H

#include "cJSON.h"
#include "config.h"
#include "llm.h"
#include <sys/stat.h>

typedef struct Session Session;

/* 界面回调 */
typedef struct {
    void (*on_text)(const char *who, const char *text, void *ud);
    void (*on_content)(const char *frag, void *ud);   /* 正文流式片段 */
    void (*on_thinking)(const char *frag, void *ud);
    void (*on_thinking_done)(void *ud);
    void (*on_tool)(const char *name, const char *summary, void *ud);
    void (*on_tool_result)(const char *name, const char *result, void *ud);
    /* 返回 1 = 允许，0 = 拒绝 */
    int  (*confirm)(const char *name, const char *detail, void *ud);
    /* 取一条排队中的插话（malloc 的字符串），没有返回 NULL */
    char *(*take_interjection)(void *ud);
    void *ud;
} SessionCallbacks;

struct Session {
    Config *cfg;
    cJSON  *messages;        /* 历史（不含 system） */
    char    sid[256];
    char    title[256];
    char    当前工程[512];
    int    已用轮数;
    int    上次归档消息数;
    int    上次清理消息数;       /* 清理冷却：新增够多才再动历史，保护缓存 */
    int    折到;             /* 游标式大折：messages[0..折到) 已折进取折卡 */
    int    折后输入;          /* 上次折叠时的 input tokens：没涨够 FOLD_GROWTH 就不再折（保护缓存） */
    char   *折卡;            /* 折卡文本，NULL = 没折过 */
    int    交接已注入;      /* 交接文档只在第一轮注入一次 */
    int    标题已生成;      /* 自动标题只做一次 */

    /* 最近一次用量 */
    int    输入, 输出, 缓存, 上下文上限;
    int    有请求用量, 缓存用量已知, 有首字;
    long long 上下文tokens;   /* 上一次请求的 prompt+completion，包括无用量时的估值 */
    double 速度, 首字, 耗时;

    /* 会话文件对账：检测外部手工修改，先备份再覆盖 */
    struct stat 文件版本;
    unsigned long long 文件内容哈希;   /* 上次写盘内容的哈希：内容一样就不算外部修改 */
    int    文件被外部改过;
    int    保存待重试;

    /* 下一条消息要一起发送的图片（cJSON 数组，元素是 image_url 片段） */
    cJSON  *待发图片;

    SessionCallbacks cb;
};

/* 创建/销毁 */
Session *session_new(Config *cfg, SessionCallbacks cb);
void     session_free(Session *s);

/* 开新会话，0 成功，失败保留原状态。 */
int session_reset(Session *s);

/* 载入历史会话，返回 0 成功 */
int  session_load(Session *s, const char *sid);

/* 取出最后一条用户消息并把这条及之后的都删掉，返回原文（新分配，调用方 free） */
char *session_take_last_user(Session *s);

/* 存当前会话 */
int session_save(Session *s);

/* 把一张本地图片附加到下一条消息。成功返回 0。 */
int session_attach_image(Session *s, const char *path, char *err, size_t errlen);
/* 清除尚未发送的图片。 */
void session_clear_images(Session *s);
/* 尚未发送的图片有几张（只数真图片，不含路径标签）。 */
int session_pending_image_count(Session *s);
/* 消息的纯文本（content 为字符串或分片数组都适用），返回值需 free。 */
char *message_text(const cJSON *message);

/* 发一条消息，跑完整一轮。返回 0 成功 */
int  session_send(Session *s, const char *input);

/* 拼系统提示词（新分配） */
char *build_system_prompt(Config *cfg, Session *s);

/* 真实发给模型的工具表（内置 + 插件 + 少量工具包工具内联），返回值需 cJSON_Delete */
cJSON *建工具定义(void);

/* 执行一个工具调用，返回结果（新分配） */
char *execute_tool(Session *s, const char *name, cJSON *args);

/*
 * 只读模式（8.4.44）：/plan 与只读 Scout 用。
 * 打开后工具表只暴露 读文件/列目录/搜内容/取网页/只读的执行命令，
 * 写文件、改文件、跑Python、管理类工具全部拒绝。
 * 进程内全局，调用方用完必须立刻 core_set_readonly(0)。
 */
void core_set_readonly(int on);
int  core_readonly(void);

/* 工具是否需要确认 */
int tool_needs_confirm(Session *s, const char *name, cJSON *args);

/* 确认来源：内核保护 / 危险命令清单 / 敏感路径 / 普通操作 */
const char *tool_confirm_kind(Session *s, const char *name, cJSON *args);

/* 压缩 */
int  session_compress_auto(Session *s);
int  session_archive(Session *s, const char *强调);
long long session_context_used(Session *s);
double session_context_ratio(Session *s);

/* 修历史里未完成的工具批次；返回修了几处 */
int  session_repair(Session *s);

#endif /* MXY_SESSION_H */
