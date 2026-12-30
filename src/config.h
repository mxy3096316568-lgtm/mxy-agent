/*
 * config.h —— 配置读取
 *
 * 所有可调项都在 工作区/配置/config.txt 里，每轮对话前重读，
 * 改完立即生效，不用重启。
 *
 * 工作区路径发现顺序：
 *   1. 环境变量 MXY_CONFIG 指定的配置文件
 *   2. 指针文件 ~/.mxy/workspace 第一行 + /配置/config.txt
 *   3. 默认 /sdcard/MXY/配置/config.txt
 */
#ifndef MXY_CONFIG_H
#define MXY_CONFIG_H

#include <stddef.h>

#define MAX_PATH_LEN 1024

/* 默认工作区。唯一写死的地方，别处一律用宏或用 cfg->workspace。 */
#define MXY_DEFAULT_WORKSPACE "/sdcard/MXY"

/* 交接文档注入上限（字节）的唯一数值来源；memory.c 回退也用这个宏 */
#define MXY_DEFAULT_HANDOFF_MAX_BYTES 12000

typedef struct {
    /* 模型 */
    char api_key[512];
    char endpoint[512];
    char model[128];
    char reasoning[16];        /* low / medium / high */
    char curl[MAX_PATH_LEN];   /* 可选：手动指定 curl 路径，空 = 自动找 */
    double temperature;        /* 温度；<0 = 不发给服务端（用服务端默认） */
    int  max_tokens;           /* 最大输出 token；0 = 不发 */

    /* 上下文 */
    int  context_k;            /* 上下文容量（K） */
    int  max_turns;            /* 单次提问最多循环轮数 */
    int  handoff_every;        /* 每几轮更新交接 */
    int  handoff_max_bytes;    /* 交接文档注入上限，超了截断；默认 12000 */
    int  vision;               /* 允许把本地图片随消息发送（多模态） */
    int  auto_title;           /* 1 = 自动给会话起标题 */
    int  context_budget;       /* 每轮输入 token 预算；0 = 用 CONTEXT_K */
    int  spill_chars;          /* 工具输出超过多少字符就落盘，0 = 不落盘 */
    int  reply_spill_chars;    /* 我的回复超过多少字符就落盘，0 = 不落盘 */
    int  args_spill_chars;     /* 工具调用参数超过多少字符就落盘，0 = 不落盘 */

    /* 压缩 */
    double prompt_at;          /* 提示阈值，默认 0.55（建议写交接） */
    double clean_at;           /* 清理阈值，默认 0.65 */
    double archive_at;         /* 归档阈值，默认 0.80 */
    int  keep_turns;           /* 归档保留轮数，默认 12 */
    int  clean_keep_tools;     /* 清理保留工具结果条数，默认 20 */
    int  clean_max_chars;      /* 清理每条截断字符，默认 800 */
    int  clean_interval;       /* 清理冷却：新增几条消息才允许再清理，默认 20 */
    int  kernel_lock;          /* 内核保护：默认开，防止模型把本体改坏 */
    int  summary_max_chars;    /* 摘要字数上限，默认 800 */
    int  fold_tokens;         /* 游标式大折阈值（上次请求 input tokens），默认 60000 */
    int  fold_growth;          /* 软档：距上次折后增长这么多 token 才再折，默认 15000 */
    int  card_max;             /* 折卡字数上限，超出自我压缩，默认 20000 */
    int  fold_keep_turns;      /* 折叠时保留最近多少轮原文，默认 3 */

    /* 工作区 */
    char workspace[MAX_PATH_LEN];
    char config_path[MAX_PATH_LEN];

    /* 开关 */
    int  shell_confirm;        /* 1 = 每条命令都确认 */
    int  tool_confirm;         /* 1 = 读写文件确认 */
    int  auto_allow;           /* 1 = 除高危外全部放行（默认） */
    char ui_style[16];         /* 交互面板框线：box/round/double/label/rule */

    /* 上限 */
    int  max_file_read;
    int  max_tool_output;
    int  inbox_on;             /* 1 = 允许 ~/.mxy/inbox 从外部灌输入；0 = 完全忽略 */
    int  connect_timeout;      /* 连接超时（秒）；0 = 用 curl 默认 */
    int  request_timeout;      /* 流式请求总超时（秒） */

    /* 事件钩子（8.4.26） */
    int  hook_timeout;         /* 单个钩子最多跑多少毫秒，默认 3000 */

    /* 9.1.10：连续只读护栏阈值 */
    int  只读报警;      /* 连续没新信息多少批开始催，默认 12；0 = 关闭护栏 */
    int  只读中止;      /* 连续没新信息多少批熔断，默认 20 */
    char hooks_dir[MAX_PATH_LEN]; /* 钩子目录，空 = $HOME/.termux/hooks */

    /* 本轮生效的危险命令清单；NULL 使用内置清单。 */
    char **dangerous;
    int    dangerous_count;

    /* 本轮生效的受信命令前缀清单（配置/受信命令.txt）。 */
    char **trusted;
    int    trusted_count;
} Config;

/* 初始化默认值 */
void config_init(Config *c);

/* 找到配置文件路径，写进 out */
void config_locate(char *out, size_t n);

/* 读配置。path 为 NULL 时自动定位。返回 0 成功 */
int  config_load(Config *c, const char *path);

/* 配置和危险命令清单一起热更新。成功时返回工作区是否变化，失败返回 -1 并保留旧值。 */
int  config_reload(Config *c);
/* 活动会话不能跨工作区搬移。-2 表示新配置需要重新启动。 */
int  config_reload_session(Config *c);

/* 检查必填项，问题写进 err。返回问题数量 */
int  config_check(const Config *c, char *err, size_t errlen);

void config_free(Config *c);

/* ---------- 路径 ---------- */

void config_dir(const Config *c, char *out, size_t n);
void config_workspace(const Config *c, char *out, size_t n);
void config_prompt_path(const Config *c, char *out, size_t n);
void config_session_dir(const Config *c, char *out, size_t n);
void config_handoff_dir(const Config *c, char *out, size_t n);

/* ---------- 读文本 ---------- */

/*
 * 读配置目录下的任意文本文件，失败返回 fallback 的副本（可能为 NULL）。
 * 调用方负责 free。
 */
char *config_read_text(const Config *c, const char *name, const char *fallback);

/* 读 提示词.md，缺文件时返回内置兜底 */
char *config_read_prompt(const Config *c);

/* 危险命令判定。命令里包含任意一条就返回 1 */
int config_is_dangerous(const Config *c, const char *command);

/* 受信命令前缀判定：命令以清单里任一行开头就返回 1（第 3 层白名单） */
int config_is_trusted(const Config *c, const char *command);

/* 布尔值解析：on/true/1/开/yes → 1 */
int config_parse_bool(const char *v, int def);

#endif
