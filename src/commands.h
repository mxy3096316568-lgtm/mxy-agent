/*
 * commands.h —— 斜杠命令
 *
 * 对应项目表 4.6。
 *
 * 命令定义在 配置/命令.txt 里：
 *     /help | 显示所有命令 | 内置 | help
 *     /note | 整理笔记     | 提示词 | 把 03-临时 的笔记整理到 02-文档
 *
 * 只有「/ + 已知命令名」才算命令，所以 /sdcard/MXY 不会被误判。
 */
#ifndef MXY_COMMANDS_H
#define MXY_COMMANDS_H

#include "config.h"

#define MAX_COMMANDS 64

typedef struct {
    char name[64];
    char desc[160];
    char type[16];      /* 内置 / 提示词 */
    char arg[1024];
} Command;

/* 从文件读命令。文件不存在则用内置兜底 */
void commands_load(const Config *cfg);

/* 这行输入是不是命令 */
int commands_is_command(const char *input);

/* 拆出命令名和参数。返回 1 是命令，0 不是 */
int commands_parse(const char *input, char *name, size_t nlen,
                   char *arg, size_t alen);

/* 帮助文本（新分配） */
char *commands_help_text(void);

/* 按名字找 */
const Command *commands_find(const char *name);

#endif
