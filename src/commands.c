/*
 * commands.c —— 斜杠命令实现
 * 本文件主要函数：
 *   commands_load     从 配置/命令.txt 加载斜杠命令表
 *   commands_parse    把「/命令 参数」拆成名字和参数
 *   commands_help_text  生成 /help 那张表
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "commands.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Command g_cmds[MAX_COMMANDS];
static int g_cmd_count = 0;

static const struct { const char *n, *d, *t, *a; } 兜底[] = {
    {"help",    "显示所有命令",        "内置", "help"},
    {"new",     "开一个新会话",        "内置", "new"},
    {"history", "列出历史会话",        "内置", "history"},
    {"open",    "打开第 N 个会话",     "内置", "open"},
    {"quit",    "退出程序",            "内置", "quit"},
    {"handoff", "更新交接文档",        "内置", "handoff"},
    {"project", "设置当前工程",        "内置", "project"},
    {"model",   "查看模型配置",        "内置", "model"},
    {"tools",   "列出可用工具",        "内置", "tools"},
    {"kits",    "列出工具包",          "内置", "kits"},
    {"compact", "压缩上下文",          "内置", "compact"},
    {"img",     "附加本地图片给模型看",  "内置", "img"},
    {"del",     "删掉第 N 个历史会话",    "内置", "delete"},
    {"retry",   "重发上一条消息",        "内置", "retry"},
};

void commands_load(const Config *cfg) {
    g_cmd_count = 0;

    char dir[MAX_PATH_LEN];
    config_dir(cfg, dir, sizeof(dir));
    char *path = path_join(dir, "命令.txt");

    int 已读 = 0;
    if (file_exists(path)) {
        char *content = read_file(path, NULL);
        if (content) {
            char *save = NULL;
            for (char *line = strtok_r(content, "\n", &save); line;
                 line = strtok_r(NULL, "\n", &save)) {
                char *s = str_trim_inplace(line);
                if (*s == '\0' || *s == '#') continue;

                /* 前三个 | 分字段，第四个字段里的 | 属于参数。 */
                char *parts[4] = {s};
                int np = 1;
                while (np < 4) {
                    char *bar = strchr(parts[np - 1], '|');
                    if (!bar) break;
                    *bar = '\0';
                    parts[np++] = bar + 1;
                }
                if (np < 3) continue;

                for (int i = 0; i < np; i++) parts[i] = str_trim_inplace(parts[i]);

                char *name = parts[0];
                if (*name == '/') name++;

                if (!*name) continue;
                if (g_cmd_count >= MAX_COMMANDS) break;

                Command *c = &g_cmds[g_cmd_count++];
                snprintf(c->name, sizeof(c->name), "%s", name);
                for (char *q = c->name; *q; q++) *q = (char)tolower((unsigned char)*q);
                snprintf(c->desc, sizeof(c->desc), "%s", parts[1]);
                snprintf(c->type, sizeof(c->type), "%s", parts[2]);
                snprintf(c->arg, sizeof(c->arg), "%s", np >= 4 ? parts[3] : "");
                已读 = 1;
            }
            free(content);
        }
    }
    free(path);

    if (!已读) {
        g_cmd_count = 0;
    }
    /* 老用户的命令.txt 里不会有新加的内置命令：缺哪条补哪条。 */
    for (size_t i = 0; i < sizeof(兜底) / sizeof(兜底[0]); i++) {
        if (!commands_find(兜底[i].n) && g_cmd_count < MAX_COMMANDS) {
            Command *c = &g_cmds[g_cmd_count++];
            snprintf(c->name, sizeof(c->name), "%s", 兜底[i].n);
            snprintf(c->desc, sizeof(c->desc), "%s", 兜底[i].d);
            snprintf(c->type, sizeof(c->type), "%s", 兜底[i].t);
            snprintf(c->arg, sizeof(c->arg), "%s", 兜底[i].a);
        }
    }
}

const Command *commands_find(const char *name) {
    if (!name || !*name) return NULL;
    for (int i = 0; i < g_cmd_count; i++) {
        if (str_ieq(g_cmds[i].name, name)) return &g_cmds[i];
    }
    return NULL;
}

int commands_is_command(const char *input) {
    if (!input) return 0;
    char *s = str_dup(input);
    char *t = str_trim_inplace(s);

    int 是 = 0;
    if (*t == '/') {
        char *p = t + 1;
        while (*p == ' ') p++;
        char name[64];
        size_t n = 0;
        while (*p && !isspace((unsigned char)*p) && n < sizeof(name) - 1) name[n++] = *p++;
        name[n] = '\0';
        if (n == 0) 是 = 1;                     /* 光打 / */
        else 是 = (commands_find(name) != NULL);
    }
    free(s);
    return 是;
}

int commands_parse(const char *input, char *name, size_t nlen,
                   char *arg, size_t alen) {
    if (name && nlen) name[0] = '\0';
    if (arg && alen) arg[0] = '\0';
    if (!input) return 0;

    char *s = str_dup(input);
    char *t = str_trim_inplace(s);
    if (*t != '/') { free(s); return 0; }

    char *p = t + 1;
    while (*p == ' ') p++;

    size_t n = 0;
    if (name && nlen > 1) {
        while (*p && !isspace((unsigned char)*p) && n < nlen - 1) name[n++] = *p++;
        name[n] = '\0';
    }
    for (char *q = name; q && *q; q++) *q = (char)tolower((unsigned char)*q);

    while (*p == ' ') p++;
    if (arg && alen) snprintf(arg, alen, "%s", p);

    /* 只有 / 时当 help */
    if (n == 0 && name) snprintf(name, nlen, "help");

    free(s);
    return 1;
}

char *commands_help_text(void) {
    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, "MXY 命令（斜杠开头，在输入框里直接敲）\n\n");

    int 宽 = 6;
    for (int i = 0; i < g_cmd_count; i++) {
        int l = (int)strlen(g_cmds[i].name);
        if (l > 宽) 宽 = l;
    }

    for (int i = 0; i < g_cmd_count; i++) {
        sb_printf(&sb, "  /%-*s  %s%s\n", 宽, g_cmds[i].name, g_cmds[i].desc,
                  strcmp(g_cmds[i].type, "内置") ? "  ·" : "");
    }
    /* 只有真的存在“提示词”类命令时，才打这句提示 */
    int 有提示词 = 0;
    for (int i = 0; i < g_cmd_count; i++)
        if (strcmp(g_cmds[i].type, "内置") != 0) { 有提示词 = 1; break; }
    if (有提示词)
        sb_append(&sb, "\n带 · 的是预设提示词，输入后直接发给 AI\n");
    else
        sb_append(&sb, "\n（这些都是程序自己执行的，不会发给 AI）\n");
    return sb_take(&sb);
}
