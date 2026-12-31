/*
 * util.h —— 通用工具
 *
 * C 里最烦的是字符串。所以这里先做一个能自动增长的字符串缓冲（StrBuf），
 * 后面所有拼接、解析都用它，不用到处 malloc/realloc。
 */
#ifndef MXY_UTIL_H
#define MXY_UTIL_H

#include <stddef.h>

#include "compat.h"

/* ============================================================
 * 动态字符串
 * ============================================================ */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

/* 9.1.30：致命退出（OOM）前收拾现场的钩子，main 里挂上 term_restore_now */
extern void (*g_mxy_fatal_cleanup)(void);

/* 9.1.31：恢复终端之后、退出之前，尽力保存一次当前会话（main 里挂上）。
 * 没挂就跳过；挂上的函数自己也不能再靠分配内存。 */
extern void (*g_mxy_fatal_save)(void);

void  sb_init(StrBuf *sb);
void  sb_free(StrBuf *sb);
void  sb_clear(StrBuf *sb);
void  sb_reserve(StrBuf *sb, size_t need);

void  sb_append(StrBuf *sb, const char *s);
void  sb_append_len(StrBuf *sb, const char *s, size_t n);
void  sb_append_char(StrBuf *sb, char c);
void  sb_printf(StrBuf *sb, const char *fmt, ...);

/* 取走内部指针（调用方负责 free），并把 sb 清空 */
char *sb_take(StrBuf *sb);

/* ============================================================
 * 文件
 * ============================================================ */

char *read_file(const char *path, size_t *out_len);   /* 失败返回 NULL */
/* 最多读取 max_bytes；truncated 非空时报告是否仍有未读数据。 */
char *read_file_limited(const char *path, size_t max_bytes,
                        size_t *out_len, int *truncated);
int   write_file(const char *path, const char *content); /* 0 成功 */
int   file_exists(const char *path);
int   dir_exists(const char *path);
int   mkdir_p(const char *path);
long  file_mtime(const char *path);   /* 0 表示不存在 */

/* ============================================================
 * 字符串
 * ============================================================ */

/* 标准 base64（无换行），失败返回 NULL。 */
char *base64_encode(const unsigned char *data, size_t len);

char *str_dup(const char *s);
char *str_dup_n(const char *s, size_t n);
char *str_trim_inplace(char *s);      /* 去两端空白，返回 s */
int   str_starts(const char *s, const char *prefix);
int   str_ends(const char *s, const char *suffix);
int   str_ieq(const char *a, const char *b);   /* 忽略大小写比较 */
char *str_lower_dup(const char *s);

/*
 * 命令规范化（9.1.17）：把「写法不同、意思一样」的命令压成同一串，
 * 给三处判定（config.c 危险清单 / core.c 额外危险命令 / tools.c 内核锁）
 * 共用，免得各写一份、空格多一个就漏。
 *   - 行尾续行（\ + 换行）删掉
 *   - $IFS / ${IFS} 换成空格
 *   - 引号、反斜杠本身抹掉（"r"m → rm，r\m → rm）
 *   - 连续空白（空格/制表/换行）压成一个空格
 * 返回新分配的字符串，调用方 free。
 */
char *命令规范化(const char *cmd);

/*
 * 9.1.31：剥掉段首的透明包装词（env / sudo / nohup / time / exec / command /
 * xargs / builtin / setsid / nice / ionice / stdbuf / timeout），返回真实命令
 * 起始位置（指向 seg 内部）。
 *
 * 宽容=0：只认 -i / -n 这种干净单开关，认不出就返回 NULL —— 只读判定用，
 *         宁可判成非只读。
 * 宽容=1：跳过所有开关（带值的开关连值一起跳）、env 的 VAR=赋值、timeout
 *         的时长 —— 危险判定用，尽量往里看。
 * 返回 NULL = 剥不掉，或剥完没有真实命令。
 */
const char *命令剥包装段(const char *seg, int 宽容);

/*
 * 9.1.31：把一条命令「展开」成多行文本：
 *   规范化原文 + 去引号版 + 每段剥掉包装词后的真命令 + 递归进去的内层命令
 *   （sh -c '…' / eval / find -exec）。
 * 危险命令判定（config.c）和防注入闸（guard.c）共用这一份解析。
 * *不确定（可为 NULL）：1 = 有认不出的写法（$()、反引号、变量、less 的 !），
 * 调用方要把它当「危险/不放行」。返回值要 free。
 */
char *命令展开(const char *cmd, int *不确定);

/* 把 s 里所有 from 换成 to，返回新分配的字符串 */
char *str_replace_all(const char *s, const char *from, const char *to);

/*
 * 把一段文字安全地转义成 shell 单引号参数。
 * 例如：it's  →  'it'\''s'
 * 返回值要 free。命令拼接一律用它，别手工写 '%s'，
 * 否则原文里只要有单引号（很常见），整条命令就断掉。
 */
char *sh_quote(const char *s);

/*
 * 找一个真能跑的 curl，返回内部静态字符串（不要 free）。
 * override 非空时优先用它（来自 config 的 CURL）。
 * 全都跑不起来时返回空串，调用方负责报错。
 *
 * 为什么要找：Termux 前缀里的 curl 可能因为缺 libcurl 而链接失败，
 * 而系统里往往还有另一个能用的 curl（比如 /usr/bin/curl）。
 */
const char *find_curl(const char *override);

/* 去掉 <!-- ... --> 注释（给配置文件用：注释只给人看，不花 token）。要 free。 */
char *strip_html_comments(const char *s);

/* 按 UTF-8 字符边界截断并复制一份（最多 max_bytes 字节）。要 free。 */
char *utf8_truncate_dup(const char *s, size_t max_bytes);

/* ============================================================
 * 路径与目录
 * ============================================================ */

char *path_join(const char *a, const char *b);        /* 新分配 */
char *path_expand_home(const char *p);                /* ~ 展开 */

/*
 * 临时文件路径（新分配，调用方 free）。
 *
 * 安卓的 Termux 没有 /tmp，写死 /tmp 会得到「写临时文件失败」。
 * 这里按顺序找第一个真正可写的目录：
 *   $TMPDIR → $PREFIX/tmp → /tmp → 工作区/03-临时 → ~/.mxy/tmp → 当前目录
 * workspace 可以传 NULL（比如 MCP 客户端没有配置对象时）。
 */
char *temp_file_path(const char *workspace, const char *name);
int   list_dir(const char *path, char ***out, int *count);  /* 返回名字数组 */
void  free_list(char **list, int count);

/* ============================================================
 * 时间
 * ============================================================ */

void time_now_str(char *buf, size_t size);        /* 2026-12-08 03:56:00 */
void time_now_compact(char *buf, size_t size);    /* 20261208-035600 */
char *time_now_short(void);                      /* 新分配："2026-12-08 周二 03:56" */
double time_now_epoch(void);                     /* Unix 时间戳，含小数秒 */
#define MXY_MESSAGE_TIMESTAMP "时间戳"             /* 会话消息的本地字段 */

/* ============================================================
 * 显示宽度（中文算 2 列）
 * ============================================================ */

int  display_width(const char *s);
int  utf8_char_len(unsigned char c);
int  utf8_next(const unsigned char *p);   /* 这个字符的安全字节数，坏字节返回 1 */

/* 把字节长度收缩到不切断 UTF-8 字符的位置。返回安全长度（<= max_bytes） */
size_t utf8_safe_len(const char *s, size_t max_bytes);

/* ============================================================
 * 日志
 * ============================================================ */

void log_debug(const char *fmt, ...);

/* MXY_KERNEL_UNLOCK 是否明确表示「开」（1/on/true/yes/开） */
int kernel_unlock_env(void);

/* 把非法 UTF-8 字节替换成 ?（新分配） */
char *utf8_清洗(const char *in);

#endif
