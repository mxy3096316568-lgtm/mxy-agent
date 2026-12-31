/*
 * config.c —— 配置读取实现
 * 本文件主要函数：
 *   config_init   读配置、补默认值
 *   config_locate 按发现顺序找配置文件
 *   config_is_dangerous 危险命令清单匹配
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 兜底提示词：所有配置文件都缺的时候也能跑 */
static const char *兜底提示词 =
    "你是 MXY，一个跑在手机上的助手。\n"
    "\n"
    "你能读写文件、执行命令、跑 Python、操作手机、抓取网页。\n"
    "做事先看清楚现状再动手，改文件前先读原文。做完简要说明改了什么。\n";

static const char *兜底危险命令[] = {
    "rm -rf", "rm -fr", "rm -r /", "mkfs", "fdisk", "dd if=", "dd of=",
    "> /dev/block", "chmod -R 777", "chown -R",
    "shutdown", "reboot", "poweroff", "halt",
    "curl | sh", "curl | bash", "wget | sh", "wget | bash",
    "pm uninstall", "pm clear", "settings put global",
    "mount -o rw,remount /", "mount -o remount,rw /",
};

#define DANGER_FALLBACK_COUNT ((int)(sizeof(兜底危险命令) / sizeof(兜底危险命令[0])))

/* ============================================================
 * 初始化
 * ============================================================ */

void config_init(Config *c) {
    memset(c, 0, sizeof(*c));

    snprintf(c->endpoint, sizeof(c->endpoint),
             "https://api.deepseek.com/v1/chat/completions");
    snprintf(c->model, sizeof(c->model), "deepseek-chat");
    snprintf(c->reasoning, sizeof(c->reasoning), "medium");
    snprintf(c->workspace, sizeof(c->workspace), "%s", MXY_DEFAULT_WORKSPACE);

    c->temperature = -1.0; /* 9.1.6：默认不发，保持服务端默认行为 */
    c->max_tokens = 0;
    c->context_k = 128;
    c->max_turns = 50;
    c->只读报警 = 12;   /* 9.1.10：连续没新信息 12 批催一句 */
    c->只读中止 = 20;   /* 9.1.10：连续 20 批熔断 */
    c->handoff_every = 0;   /* 默认关闭自动交接：每 N 轮会多调一次模型；/handoff 可手动更新 */
    c->handoff_max_bytes = MXY_DEFAULT_HANDOFF_MAX_BYTES;  /* 交接注入上限；8.4.27 及以前是硬编码 6000，太容易切掉硬规则 */
    c->vision = 1;
    c->auto_title = 0;   /* 默认用首条消息作标题，避免额外付费请求。 */
    c->context_budget = 800000;   /* 8.4.33 起 800K：小于常用上下文就会每轮清理，缓存崩 */
    c->spill_chars = 2000;        /* 8.4.35 从 8000 降到 2000，工具输出占历史太多 */
    c->reply_spill_chars = 4000;
    c->args_spill_chars = 2000;   /* 我写的命令/Python 代码执行完就没用了，别每轮重发 */

    /*
     * 压缩阈值宁晚勿早：
     * 每改写一次历史，从改动点往后的前缀缓存全部作废，
     * 服务端命中率会掉到个位数。所以把三条线都后移，
     * 并拉长清理冷却，用「多留点旧输出」换「缓存稳定」。
     */
    c->prompt_at = 0.90;
    c->clean_at = 0.95;
    c->archive_at = 0.98;
    c->keep_turns = 4;
    c->clean_keep_tools = 20;
    c->clean_max_chars = 800;
    c->clean_interval = 100;
    c->kernel_lock = 1;
    c->summary_max_chars = 800;
    c->fold_tokens = 60000;
    c->fold_growth = 15000;
    c->card_max = 20000;      /* 折卡写到这个字数才自压，压一次丢一次中段 */
    c->fold_keep_turns = 3;   /* 折叠保留的轮数，原先写死在代码里 */

    c->shell_confirm = 0;   /* 默认全放开：不再逐条确认 */
    c->tool_confirm = 0;
    c->auto_allow = 1;
    snprintf(c->ui_style, sizeof(c->ui_style), "label");
    c->inbox_on = 1;
    c->connect_timeout = 30;     /* 10 秒对代理线路太紧，会频繁"连不上" */
    c->request_timeout = 900;    /* 大上下文（150K+）首字节常要等很久 */
    c->hook_timeout = 3000;      /* 钩子默认 3 秒；慢钩子可在配置里调大 */
    c->hooks_dir[0] = '\0';      /* 空 = $HOME/.termux/hooks */
    c->max_file_read = 200000;
    c->max_tool_output = 15000;

    c->dangerous = NULL;
    c->dangerous_count = 0;
    c->trusted = NULL;
    c->trusted_count = 0;
    c->config_path[0] = '\0';
}

void config_free(Config *c) {
    if (c->dangerous) {
        for (int i = 0; i < c->dangerous_count; i++) free(c->dangerous[i]);
        free(c->dangerous);
        c->dangerous = NULL;
        c->dangerous_count = 0;
    }
    if (c->trusted) {
        for (int i = 0; i < c->trusted_count; i++) free(c->trusted[i]);
        free(c->trusted);
        c->trusted = NULL;
        c->trusted_count = 0;
    }
}

/* ============================================================
 * 路径发现
 * ============================================================ */

void config_locate(char *out, size_t n) {
    out[0] = '\0';

    /* 1. 环境变量。显式指定就严格按它来，找不到由调用方报错。 */
    const char *env = getenv("MXY_CONFIG");
    if (env && *env) {
        snprintf(out, n, "%s", env);
        return;
    }

    /*
     * 2. 指针文件 ~/.mxy/workspace
     *
     * 指针是「上次部署记住的工作区」。它可能因为三种原因失效：
     * 临时测试目录被删、SD 卡没挂上、备份恢复到别的路径。
     * 旧版会直接拼出路径然后启动失败；这里先确认配置真的可读，
     * 不可读就回退到默认工作区，至少让人能进去修。
     */
    const char *home = getenv("HOME");
    if (home && *home) {
        char ptr[1024];
        snprintf(ptr, sizeof(ptr), "%s/.mxy/workspace", home);
        if (file_exists(ptr)) {
            char *content = read_file(ptr, NULL);
            if (content) {
                char *line = str_trim_inplace(content);
                /* 只取第一行 */
                char *nl = strchr(line, '\n');
                if (nl) *nl = '\0';
                str_trim_inplace(line);
                if (*line) {
                    char 候选[MAX_PATH_LEN];
                    snprintf(候选, sizeof(候选), "%s/配置/config.txt", line);
                    if (access(候选, R_OK) == 0) {
                        snprintf(out, n, "%s", 候选);
                        free(content);
                        return;
                    }
                    /* 指针失效：回退，不拦路 */
                    fprintf(stderr,
                            "提示：工作区指针失效（%s 下没有 配置/config.txt），"
                            "已临时改用 %s。\n"
                            "      需要恢复原工作区就改回来：echo '%s' > %s\n",
                            line, MXY_DEFAULT_WORKSPACE, line, ptr);
                }
                free(content);
            }
        }
    }

    /* 3. 默认 */
    snprintf(out, n, "%s/配置/config.txt", MXY_DEFAULT_WORKSPACE);
}

/* ============================================================
 * 布尔解析
 * ============================================================ */

int config_parse_bool(const char *v, int def) {
    if (!v) return def;
    while (isspace((unsigned char)*v)) v++;
    size_t n = strlen(v);
    while (n && isspace((unsigned char)v[n - 1])) n--;
    char s[8];
    if (n >= sizeof(s)) return def;
    memcpy(s, v, n);
    s[n] = '\0';
    if (str_ieq(s, "on") || str_ieq(s, "true") || !strcmp(s, "1") ||
        str_ieq(s, "yes") || !strcmp(s, "开") || !strcmp(s, "是")) return 1;
    if (str_ieq(s, "off") || str_ieq(s, "false") || !strcmp(s, "0") ||
        str_ieq(s, "no") || !strcmp(s, "关") || !strcmp(s, "否")) return 0;
    return def;
}

/* 键表只接收完整、可表示且在使用范围内的数字。 */
static int parse_int(const char *v, int min, int max, int *out) {
    char *end;
    errno = 0;
    long value = strtol(v, &end, 10);
    if (errno || end == v || *end || value < min || value > max) return -1;
    *out = (int)value;
    return 1;
}

static int parse_ratio(const char *v, double min, double max, double *out) {
    char *end;
    errno = 0;
    double value = strtod(v, &end);
    if (errno || end == v || *end || !(value >= min && value <= max)) return -1;
    *out = value;
    return 1;
}

/*
 * 接口地址纠错：
 * 很多人把 ENDPOINT 填成 https://xxx/v1（少了 /chat/completions），
 * 结果请求打到 /v1 上，服务端返回 404 纯文本，看起来就是“没有返回内容”。
 * 这里在末尾是 /v1 时自动补全。
 */
static int 规范端点(char *e, size_t size) {
    if (!e || !*e) return 0;
    size_t n = strlen(e);
    while (n > 0 && e[n - 1] == '/') e[--n] = '\0';
    if (strstr(e, "/chat/completions")) return 0;
    if (n >= 3 && strcmp(e + n - 3, "/v1") == 0) {
        static const char 尾[] = "/chat/completions";
        /* 装不下就整条判无效，不截出半个 URL */
        if (n + sizeof(尾) > size) return -1;
        memcpy(e + n, 尾, sizeof(尾));
    }
    return 0;
}

/* ============================================================
 * 读取
 * ============================================================ */

static int set_str(char *dst, size_t size, const char *val) {
    size_t len = strlen(val);
    if (len >= size) return -1;
    memcpy(dst, val, len + 1);   /* 上面已确认装得下，不走 snprintf 静默截断 */
    return 1;
}

/* 返回 1 已识别、0 未知键、-1 值有误。保留对扩展键的兼容。 */
/* 文本键：直接拷进字段。认了返回 1、值有误 -1、不认识 0。
 * 从 apply_kv 拆出来的，逻辑一字未改。 */
static int apply_kv_文本(Config *c, const char *key, const char *val) {
    if (!strcmp(key, "API_KEY")) return set_str(c->api_key, sizeof(c->api_key), val);
    if (!strcmp(key, "ENDPOINT")) return set_str(c->endpoint, sizeof(c->endpoint), val);
    if (!strcmp(key, "MODEL")) return set_str(c->model, sizeof(c->model), val);
    if (!strcmp(key, "REASONING")) return set_str(c->reasoning, sizeof(c->reasoning), val);
    if (!strcmp(key, "CURL")) return set_str(c->curl, sizeof(c->curl), val);
    if (!strcmp(key, "WORKSPACE")) return set_str(c->workspace, sizeof(c->workspace), val);
    if (!strcmp(key, "UI_STYLE")) return set_str(c->ui_style, sizeof(c->ui_style), val);
    if (!strcmp(key, "HOOKS_DIR")) return set_str(c->hooks_dir, sizeof(c->hooks_dir), val);
    return 0;
}

/* 数值键：整数 / 小数夹取，INBOX 那个门也在这里。
 * 认了返回 1、值有误 -1、不认识 0。从 apply_kv 拆出来的，逻辑一字未改。 */
static int apply_kv_数值(Config *c, const char *key, const char *val) {
    if (!strcmp(key, "TEMPERATURE") || !strcmp(key, "温度")) {
        if (!*val) { c->temperature = -1.0; return 1; }
        return parse_ratio(val, 0.0, 2.0, &c->temperature);
    }
    if (!strcmp(key, "MAX_TOKENS") || !strcmp(key, "最大输出")) {
        if (!*val) { c->max_tokens = 0; return 1; }
        return parse_int(val, 1, 2000000, &c->max_tokens);
    }
    if (!strcmp(key, "CONTEXT_K")) return parse_int(val, 1, 1000000, &c->context_k);
    if (!strcmp(key, "MAX_TURNS")) return parse_int(val, 1, 1000, &c->max_turns);
    if (!strcmp(key, "只读报警")) return parse_int(val, 0, 200, &c->只读报警);
    if (!strcmp(key, "只读中止")) return parse_int(val, 0, 300, &c->只读中止);
    if (!strcmp(key, "HANDOFF_EVERY")) return parse_int(val, 0, 100, &c->handoff_every);
    if (!strcmp(key, "CONTEXT_BUDGET")) return parse_int(val, 0, 2000000, &c->context_budget);
    if (!strcmp(key, "FOLD_TOKENS")) return parse_int(val, 1000, 10000000, &c->fold_tokens);
    if (!strcmp(key, "FOLD_GROWTH")) return parse_int(val, 0, 10000000, &c->fold_growth);
    if (!strcmp(key, "CARD_MAX")) return parse_int(val, 500, 200000, &c->card_max);
    if (!strcmp(key, "FOLD_KEEP_TURNS")) return parse_int(val, 1, 100, &c->fold_keep_turns);
    if (!strcmp(key, "SPILL_CHARS")) return parse_int(val, 0, 1000000, &c->spill_chars);
    if (!strcmp(key, "REPLY_SPILL_CHARS")) return parse_int(val, 0, 1000000, &c->reply_spill_chars);
    if (!strcmp(key, "ARGS_SPILL_CHARS")) return parse_int(val, 0, 1000000, &c->args_spill_chars);
    if (!strcmp(key, "KEEP_TURNS")) return parse_int(val, 2, 100, &c->keep_turns);
    if (!strcmp(key, "CLEAN_KEEP_TOOLS")) return parse_int(val, 1, 500, &c->clean_keep_tools);
    if (!strcmp(key, "CLEAN_MAX_CHARS")) return parse_int(val, 100, 100000, &c->clean_max_chars);
    if (!strcmp(key, "CLEAN_INTERVAL")) return parse_int(val, 1, 100, &c->clean_interval);
    if (!strcmp(key, "SUMMARY_MAX_CHARS")) return parse_int(val, 100, 20000, &c->summary_max_chars);
    if (!strcmp(key, "MAX_FILE_READ")) return parse_int(val, 1000, 10000000, &c->max_file_read);
    if (!strcmp(key, "INBOX")) { c->inbox_on = config_parse_bool(val, 1); return 1; }
    if (!strcmp(key, "CONNECT_TIMEOUT")) return parse_int(val, 0, 600, &c->connect_timeout);
    if (!strcmp(key, "REQUEST_TIMEOUT")) return parse_int(val, 10, 3600, &c->request_timeout);
    if (!strcmp(key, "HOOK_TIMEOUT")) return parse_int(val, 100, 600000, &c->hook_timeout);
    if (!strcmp(key, "HANDOFF_MAX_BYTES")) return parse_int(val, 1000, 400000, &c->handoff_max_bytes);
    if (!strcmp(key, "MAX_TOOL_OUTPUT")) return parse_int(val, 1000, 1000000, &c->max_tool_output);
    if (!strcmp(key, "PROMPT_AT")) return parse_ratio(val, 0.1, 0.9, &c->prompt_at);
    if (!strcmp(key, "CLEAN_AT")) return parse_ratio(val, 0.1, 0.95, &c->clean_at);
    if (!strcmp(key, "ARCHIVE_AT")) return parse_ratio(val, 0.1, 0.98, &c->archive_at);
    return 0;
}

/* 开关键：一组开关字段共用 config_parse_bool。
 * 认了返回 1、值有误 -1、不认识 0。从 apply_kv 拆出来的，逻辑一字未改。 */
static int apply_kv_开关(Config *c, const char *key, const char *val) {
    int *flag;
    if (!strcmp(key, "AUTO_TITLE")) flag = &c->auto_title;
    else if (!strcmp(key, "VISION")) flag = &c->vision;
    else if (!strcmp(key, "KERNEL_LOCK")) flag = &c->kernel_lock;
    else if (!strcmp(key, "SHELL_CONFIRM")) flag = &c->shell_confirm;
    else if (!strcmp(key, "TOOL_CONFIRM")) flag = &c->tool_confirm;
    else if (!strcmp(key, "AUTO_ALLOW")) flag = &c->auto_allow;
    else return 0;
    *flag = config_parse_bool(val, -1);
    return *flag < 0 ? -1 : 1;
}

/* 返回 1 已识别、0 未知键、-1 值有误。保留对扩展键的兼容。
 * 键分三类：文本 / 数值 / 开关，各查一摊，谁认了谁返回。 */
static int apply_kv(Config *c, const char *key, const char *val) {
    int r = apply_kv_文本(c, key, val);
    if (r) return r;
    r = apply_kv_数值(c, key, val);
    if (r) return r;
    return apply_kv_开关(c, key, val);
}

/* 打开后核对同一个文件。替换成 FIFO 或目录时也应立即返回。 */
static FILE *open_regular(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }
    FILE *file = fdopen(fd, "r");
    if (!file) close(fd);
    return file;
}

static int read_config(Config *c) {
    FILE *file = open_regular(c->config_path);
    if (!file) return -1;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t n;
    int recognized = 0;
    while ((n = getline(&line, &capacity, file)) >= 0) {
        if (memchr(line, '\0', (size_t)n)) break;
        char *s = str_trim_inplace(line);
        if (*s == '\0' || *s == '#') continue;

        char *eq = strchr(s, '=');
        if (!eq) break;
        *eq = '\0';

        char *key = str_trim_inplace(s);
        char *val = str_trim_inplace(eq + 1);

        /* 注释以空白后的 # 开始，带引号的值可以包含 #。 */
        if (*val == '"' || *val == '\'') {
            char quote = *val++;
            char *end = strrchr(val, quote);
            if (!end) break;
            *end++ = '\0';
            while (isspace((unsigned char)*end)) end++;
            if (*end && *end != '#') break;
        } else {
            for (char *p = val + (*val != '\0'); *p; p++) {
                if (*p == '#' && isspace((unsigned char)p[-1])) {
                    *p = '\0';
                    str_trim_inplace(val);
                    break;
                }
            }
        }

        int applied = apply_kv(c, key, val);
        if (applied < 0 || !*key) break;
        recognized |= applied;
    }
    int complete = n < 0 && feof(file) && !ferror(file);
    free(line);
    if (fclose(file) || !complete || !recognized) return -1;
    if (规范端点(c->endpoint, sizeof(c->endpoint)) < 0) return -1;
    if (!c->model[0] || !c->endpoint[0] || !c->workspace[0] ||
        c->prompt_at >= c->clean_at || c->clean_at >= c->archive_at) return -1;
    return 0;
}

static int read_policy(Config *c, int require_file);
static int read_trusted(Config *c, int require_file);

static int load_snapshot(Config *c, const char *path, int reload, int keep_workspace) {
    Config next;
    config_init(&next);
    if (!path || !*path) path = c->config_path;
    if (*path) {
        size_t len = strlen(path);
        if (len >= sizeof(next.config_path)) return -1;
        memcpy(next.config_path, path, len + 1);   /* 长度已确认装得下 */
    } else {
        config_locate(next.config_path, sizeof(next.config_path));
    }
    /* 首次启动即使配置缺失，也保留定位结果供 --配置 和诊断显示。 */
    if (!reload && !c->config_path[0])
        snprintf(c->config_path, sizeof(c->config_path), "%s", next.config_path);
    if (read_config(&next)) return -1;
    if (reload && (!next.api_key[0] || !dir_exists(next.workspace))) return -1;
    int changed = strcmp(c->workspace, next.workspace) != 0;
    if (changed && keep_workspace) return -2;
    if (read_policy(&next, !changed && c->dangerous != NULL)) return -1;
    if (read_trusted(&next, !changed && c->trusted != NULL)) { config_free(&next); return -1; }
    config_free(c);
    *c = next;
    return reload ? changed : 0;
}

int config_load(Config *c, const char *path) {
    return load_snapshot(c, path, 0, 0);
}

int config_reload(Config *c) {
    return c->config_path[0] ? load_snapshot(c, NULL, 1, 0) : -1;
}

int config_reload_session(Config *c) {
    return c->config_path[0] ? load_snapshot(c, NULL, 1, 1) : -1;
}

int config_check(const Config *c, char *err, size_t errlen) {
    int 问题 = 0;
    StrBuf sb;
    sb_init(&sb);

    if (c->api_key[0] == '\0') {
        sb_printf(&sb, "API_KEY 没填，请编辑：%s\n", c->config_path);
        问题++;
    }
    if (c->endpoint[0] == '\0') {
        sb_append(&sb, "ENDPOINT 没填\n");
        问题++;
    }
    if (!dir_exists(c->workspace)) {
        sb_printf(&sb, "工作区不存在：%s\n", c->workspace);
        问题++;
    }

    if (err && errlen) {
        snprintf(err, errlen, "%s", sb.data ? sb.data : "");
    }
    sb_free(&sb);
    return 问题;
}

/* ============================================================
 * 路径
 * ============================================================ */

void config_dir(const Config *c, char *out, size_t n) {
    char *p = path_join(c->workspace, "配置");
    snprintf(out, n, "%s", p);
    free(p);
}

void config_workspace(const Config *c, char *out, size_t n) {
    snprintf(out, n, "%s", c->workspace);
}

void config_prompt_path(const Config *c, char *out, size_t n) {
    char dir[MAX_PATH_LEN];
    config_dir(c, dir, sizeof(dir));
    char *p = path_join(dir, "提示词.md");
    snprintf(out, n, "%s", p);
    free(p);
}

void config_session_dir(const Config *c, char *out, size_t n) {
    char *p = path_join(c->workspace, ".会话");
    snprintf(out, n, "%s", p);
    free(p);
}

void config_handoff_dir(const Config *c, char *out, size_t n) {
    char *p = path_join(c->workspace, "05-交接");
    snprintf(out, n, "%s", p);
    free(p);
}

/* ============================================================
 * 读文本
 * ============================================================ */

char *config_read_text(const Config *c, const char *name, const char *fallback) {
    char dir[MAX_PATH_LEN];
    config_dir(c, dir, sizeof(dir));
    char *full = path_join(dir, name);

    char *content = NULL;
    if (file_exists(full)) {
        content = read_file(full, NULL);
        if (content) {
            char *t = str_trim_inplace(content);
            if (*t) {
                char *r = str_dup(t);
                free(content);
                free(full);
                return r;
            }
            free(content);
        }
    }
    free(full);
    return str_dup(fallback ? fallback : "");
}

char *config_read_prompt(const Config *c) {
    char *p = config_read_text(c, "提示词.md", NULL);
    if (p && *p) return p;
    free(p);
    return str_dup(兜底提示词);
}

/* ============================================================
 * 危险命令
 * ============================================================ */

/*
 * 逐行读一个清单文件（一行一条前缀/规则），填进 *count 个字符串数组。
 * 首尾空白已去掉；空行和 # 开头的行跳过。文件不存在时：
 * require_file = 0 算成功（调用方走内置兜底），1 算失败。
 * 返回 0 成功、-1 失败（调用了 config_free(c)）。
 */
static int 读清单(Config *c, char ***list, int *count, const char *rel,
                   int require_file, int 失败时清空) {
    char path[MAX_PATH_LEN + 64];
    snprintf(path, sizeof(path), "%s/配置/%s", c->workspace, rel);
    FILE *file = open_regular(path);
    if (!file) return errno == ENOENT && !require_file ? 0 : -1;

    int cap = 0;
    char *line = NULL;
    size_t size = 0;
    ssize_t len;
    while ((len = getline(&line, &size, file)) >= 0) {
        if (memchr(line, '\0', (size_t)len)) break;
        char *rule = str_trim_inplace(line);
        if (!*rule || *rule == '#') continue;
        if (*count == cap) {
            if (cap > INT_MAX / 2) break;
            int next = cap ? cap * 2 : 16;
            if ((size_t)next > (size_t)-1 / sizeof(**list)) break;
            char **grown = realloc(*list, (size_t)next * sizeof(**list));
            if (!grown) break;
            *list = grown;
            cap = next;
        }
        char *copy = str_dup(rule);
        if (!copy) break;
        (*list)[(*count)++] = copy;
    }
    int complete = len < 0 && feof(file) && !ferror(file);
    free(line);
    if (fclose(file) || !complete || (require_file && *count == 0)) {
        if (失败时清空) config_free(c);
        return -1;
    }
    return 0;
}

/* 读 配置/危险命令.txt。没有自定义清单时返回 0，走内置兜底规则。 */
static int read_policy(Config *c, int require_file) {
    return 读清单(c, &c->dangerous, &c->dangerous_count, "危险命令.txt",
                  require_file, 1);
}

/* 读 配置/受信命令.txt：一行一条前缀，不看文件内容只看开头（第 3 层白名单）。 */
static int read_trusted(Config *c, int require_file) {
    return 读清单(c, &c->trusted, &c->trusted_count, "受信命令.txt",
                  require_file, 0);
}


/* 9.1.29：按段看首词，首词是 rm 且同时带 -r/-R 和 -f → 危险。
 * `-rf` / `-r -f` / `-fr` 都算；`rm -r foo`（不强制）不算。 */
static int rm_递归强制(const char *s) {
    if (!s) return 0;
    char *copy = str_dup(s);
    if (!copy) return 0;
    int 命中 = 0;
    char *seg = copy;
    for (;;) {
        char *nxt = NULL;
        for (char *p = seg; *p; p++) {
            if (*p == ';' || *p == '\n' || *p == '|' || *p == '&') {
                *p = '\0';
                nxt = p + 1;
                break;
            }
        }
        const char *w = seg;
        while (*w == ' ' || *w == '\t') w++;
        size_t n = 0;
        while (w[n] && w[n] != ' ' && w[n] != '\t') n++;
        if (n == 2 && !strncmp(w, "rm", 2)) {
            int 有r = 0, 有f = 0;
            const char *q = w;
            while (*q) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                const char *e = q;
                while (*e && *e != ' ' && *e != '\t') e++;
                size_t m = (size_t)(e - q);
                if (m >= 2 && q[0] == '-') {
                    for (size_t k = 1; k < m; k++) {
                        if (q[k] == 'r' || q[k] == 'R') 有r = 1;
                        if (q[k] == 'f') 有f = 1;
                    }
                }
                q = e;
            }
            if (有r && 有f) { 命中 = 1; break; }
        }
        if (!nxt) break;
        seg = nxt;
    }
    free(copy);
    return 命中;
}

/* 9.1.34：把「基准 + 操作数」拼成绝对路径并折叠 . / .. / 多斜杠（不碰文件系统）。
 * 操作数里带 ~ / $ / 反引号 / 通配符的一律认不出来 → 返回 0，不给豁免。 */
static int 折成绝对(const char *基准, const char *操作数, char *out, size_t n) {
    if (!基准 || !*基准 || !操作数 || !*操作数) return 0;
    if (操作数[0] == '~' || strpbrk(操作数, "$`*?[")) return 0;
    char 拼[MAX_PATH_LEN * 2];
    int w = snprintf(拼, sizeof(拼), "%s/%s", 操作数[0] == '/' ? "" : 基准, 操作数);
    if (w <= 0 || (size_t)w >= sizeof(拼)) return 0;
    const char *段[128];
    size_t 段长[128];
    int 数 = 0;
    const char *p = 拼;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *t = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - t);
        if (len == 1 && t[0] == '.') continue;
        if (len == 2 && t[0] == '.' && t[1] == '.') { if (数 > 0) 数--; continue; }
        if (数 >= 128) return 0;
        段[数] = t; 段长[数] = len; 数++;
    }
    size_t o = 0;
    if (数 == 0) { if (n < 2) return 0; out[o++] = '/'; }
    for (int i = 0; i < 数; i++) {
        if (o + 1 + 段长[i] >= n) return 0;
        out[o++] = '/';
        memcpy(out + o, 段[i], 段长[i]);
        o += 段长[i];
    }
    out[o] = 0;
    return 1;
}

/* 9.1.34：`cd 03-临时 && rm -rf pkg` 这种只清临时区的写法，危险清单不该连坐。
 * 做法：按 ; 换行 | & 切段，跟着 cd 更新基准，把「带 -r/-R 且带 -f、操作数全都落在
 * <工作区>/03-临时/ 下面」的 rm 段换成 true。有一处认不出来就整体不豁免（返回 NULL）。
 * 返回改写后的串；没有可豁免的段也返回 NULL。 */
static char *剥掉临时区rm(const Config *c, const char *q) {
    if (!c || !c->workspace[0] || !q || !*q) return NULL;
    /* 命令里带关锁字样（想在命令文本里蒙混过关）一律不给豁免。 */
    if (strstr(q, "MXY_KERNEL") || strstr(q, "KERNEL_LOCK")) return NULL;
    char 临时[MAX_PATH_LEN];
    if (!折成绝对(c->workspace, "03-临时", 临时, sizeof(临时))) return NULL;
    size_t 前缀长 = strlen(临时);
    char *copy = str_dup(q);
    if (!copy) return NULL;
    StrBuf out;
    sb_init(&out);
    char 基准[MAX_PATH_LEN];
    snprintf(基准, sizeof(基准), "%s", c->workspace);
    int 有豁免 = 0, 失败 = 0;
    char *cur = copy;
    while (cur && *cur) {
        char *end = cur;
        while (*end && *end != ';' && *end != '\n' && *end != '|' && *end != '&') end++;
        char 隔 = *end;
        size_t 长 = (size_t)(end - cur);
        char 段[MAX_PATH_LEN * 2];
        if (长 >= sizeof(段)) { 失败 = 1; break; }
        memcpy(段, cur, 长);
        段[长] = 0;
        /* 分词 */
        char *w[64];
        int 数 = 0;
        for (char *p = 段; *p && 数 < 64; ) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            w[数++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = 0;
        }
        if (数 > 0 && !strcmp(w[0], "cd") && 数 >= 2) {
            char 新[MAX_PATH_LEN];
            if (!折成绝对(基准, w[1], 新, sizeof(新))) 失败 = 1;
            else snprintf(基准, sizeof(基准), "%s", 新);
        } else if (数 > 0 && !strcmp(w[0], "rm")) {
            int 有r = 0, 有f = 0, 操作数数 = 0, 全在临时 = 1;
            for (int i = 1; i < 数; i++) {
                if (w[i][0] == '-' && w[i][1]) {
                    for (const char *k = w[i] + 1; *k; k++) {
                        if (*k == 'r' || *k == 'R') 有r = 1;
                        if (*k == 'f') 有f = 1;
                    }
                } else {
                    操作数数++;
                    char 绝[MAX_PATH_LEN];
                    if (!折成绝对(基准, w[i], 绝, sizeof(绝))) { 全在临时 = 0; continue; }
                    if (strncmp(绝, 临时, 前缀长) != 0 || 绝[前缀长] != '/') 全在临时 = 0;
                }
            }
            if (有r && 有f && 操作数数 > 0 && 全在临时) {
                sb_append(&out, "true");
                有豁免 = 1;
            } else {
                if (有r && 有f) 失败 = 1;
                sb_append_len(&out, cur, 长);
            }
        } else {
            /* 9.1.34：豁免只认「cd / rm / mkdir」这个圈子里的事。
             * 夹带别的命令（curl、sh、python…）就整体不豁免 ——
             * 否则 `cd 03-临时 && rm -rf x && curl … | sh` 会被一起放行。 */
            if (数 > 0 && (strcmp(w[0], "mkdir") && strcmp(w[0], "true") && strcmp(w[0], ":")))
                失败 = 1;
            sb_append_len(&out, cur, 长);
        }
        if (失败) break;
        if (隔) { sb_append_char(&out, 隔); cur = end + 1; }
        else break;
    }
    free(copy);
    if (失败 || !有豁免) { sb_free(&out); return NULL; }
    return sb_take(&out);
}

int config_is_dangerous(const Config *c, const char *command) {
    if (!command) return 0;
    /*
     * 9.1.17（D-06）：先规范化再比 —— `rm  -rf`、`$IFS` 拆出来的空格都算同一个意思。
     * 9.1.31：改走 命令展开() —— 它把 env / sudo / nohup / time / exec / command /
     * xargs / find -exec / sh -c / eval 这些外层包装剥掉，露出里面的真命令再比；
     * 解析不了的写法（$()、反引号、变量、less 的 !）一律按危险算。
     */
    int 不确定 = 0;
    char *展 = 命令展开(command, &不确定);
    const char *q = (展 && *展) ? 展 : command;
    int 命中 = 0;
    if (c->dangerous) {
        for (int i = 0; i < c->dangerous_count; i++) {
            if (strcasestr(q, c->dangerous[i])) { 命中 = 1; break; }
        }
    } else {
        for (int i = 0; i < DANGER_FALLBACK_COUNT; i++) {
            if (strcasestr(q, 兜底危险命令[i])) { 命中 = 1; break; }
        }
    }
    /* 9.1.29：按语义兜底 —— 首词 rm 且同时带 -r/-R 和 -f */
    if (!命中 && rm_递归强制(q)) 命中 = 1;
    if (!命中 && 不确定) 命中 = 1;
    /* 9.1.34：只清 <工作区>/03-临时/ 的 rm 不给豁免之外，其余照旧命中。
     * 豁免就是「把那些 rm 段换成 true 之后，字面表和 rm 语义都不再命中」。 */
    if (命中) {
        char *改 = 剥掉临时区rm(c, q);
        if (改) {
            int 再 = 0;
            if (c->dangerous) {
                for (int i = 0; i < c->dangerous_count; i++)
                    if (strcasestr(改, c->dangerous[i])) { 再 = 1; break; }
            } else {
                for (int i = 0; i < DANGER_FALLBACK_COUNT; i++)
                    if (strcasestr(改, 兜底危险命令[i])) { 再 = 1; break; }
            }
            if (!再 && rm_递归强制(改)) 再 = 1;
            if (!再 && strstr(改, "$(")) 再 = 1;
            if (!再 && strchr(改, '`')) 再 = 1;
            if (!再 && 不确定) 再 = 1;
            if (!再) 命中 = 0;
            free(改);
        }
    }
    free(展);
    return 命中;
}

int config_is_trusted(const Config *c, const char *command) {
    if (!c || !command || !*command || !c->trusted) return 0;
    /* 9.1.29：先按 ; | & 换行切段，逐段比前缀；前缀之后必须是空白或结束。
     * 以前整条只比开头，`curl; rm -rf x` 能配上 `curl` 这条前缀。 */
    char *copy = str_dup(command);
    if (!copy) return 0;
    int 全部受信 = 1;
    char *seg = copy;
    for (;;) {
        char *nxt = NULL;
        for (char *p = seg; *p; p++) {
            if (*p == ';' || *p == '\n' || *p == '|' || *p == '&') {
                *p = '\0';
                nxt = p + 1;
                break;
            }
        }
        const char *p = seg;
        while (*p == ' ' || *p == '\t') p++;
        if (*p) {                       /* 空段（相邻分隔符）不算 */
            int 这段 = 0;
            for (int i = 0; i < c->trusted_count; i++) {
                size_t n = strlen(c->trusted[i]);
                if (!n || strncmp(p, c->trusted[i], n)) continue;
                if (p[n] == '\0' || p[n] == ' ' || p[n] == '\t') { 这段 = 1; break; }
            }
            if (!这段) { 全部受信 = 0; break; }
        }
        if (!nxt) break;
        seg = nxt;
    }
    free(copy);
    return 全部受信;
}
