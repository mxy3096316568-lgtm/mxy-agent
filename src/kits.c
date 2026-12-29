/*
 * kits.c —— 工具包实现
 * 本文件主要函数：
 *   kits_scan     扫工具包目录
 *   kits_enable   启用一个工具包
 *   kits_run_tool 调工具包里的工具
 *   kits_index_text 拼工具包索引（进提示词）
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "kits.h"
#include "mcp.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_KITS 64

typedef struct {
    char dir[MAX_PATH_LEN];
    char dirname[256];
    char name[256];
    char one_line[256];
    int  default_on;
    char type[32];            /* mcp / 插件 / 内置 */
    int  enabled;
    char config_error[256];
    char load_error[256];

    /* mcp */
    char url[512];
    int  timeout;
    char groups[512];         /* 逗号分隔的前缀 */

    /* 自动重连（按需，带退避，避免每轮死等） */
    double 上次尝试;
    int    失败次数;

    /* 插件 */
    char command[512];
    cJSON *params;

    /* 加载后的工具定义（cJSON 数组，元素是完整的 function 定义） */
    cJSON *tools;
} Kit;

static Kit g_kits[MAX_KITS];
static int g_kit_count = 0;

/* ============================================================
 * frontmatter
 * ============================================================ */

/* 从说明书里取某个字段（简单扫描 --- ... --- 之间） */
static void 取frontmatter(const char *path, const char *key, char *out, size_t n) {
    out[0] = '\0';
    char *content = read_file(path, NULL);
    if (!content) return;

    int 在里 = 0;
    char *save = NULL;
    for (char *line = strtok_r(content, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *s = str_trim_inplace(line);
        if (!strcmp(s, "---")) {
            if (在里) break;
            在里 = 1;
            continue;
        }
        if (!在里) {
            if (*s) break;   /* 第一行不是 --- 就没有 frontmatter */
            continue;
        }
        char *colon = strchr(s, ':');
        if (!colon) continue;
        *colon = '\0';
        char *k = str_trim_inplace(s);
        char *v = str_trim_inplace(colon + 1);

        /* 去引号 */
        size_t vl = strlen(v);
        if (vl >= 2 && (v[0] == '"' || v[0] == '\'') && v[vl - 1] == v[0]) {
            v[vl - 1] = '\0';
            v++;
        }

        if (!strcmp(k, key)) {
            snprintf(out, n, "%s", v);
            break;
        }
    }
    free(content);
}

/* ============================================================
 * 解析一个包
 * ============================================================ */

static void 解析包(Kit *k, const Config *cfg) {
    memset(k, 0, sizeof(*k));
    snprintf(k->dir, sizeof(k->dir), "%s", "");
    k->timeout = 30;

    (void)cfg;
}

static int 读配置json(Kit *k) {
    char *path = path_join(k->dir, "配置.json");
    char *content = read_file(path, NULL);
    free(path);
    if (!content) {
        snprintf(k->config_error, sizeof(k->config_error), "缺 配置.json");
        return -1;
    }

    cJSON *root = cJSON_ParseWithOpts(content, NULL, 1);
    free(content);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        snprintf(k->config_error, sizeof(k->config_error), "配置.json 必须是合法 JSON 对象");
        return -1;
    }

    cJSON *t = cJSON_GetObjectItem(root, "类型");
    snprintf(k->type, sizeof(k->type), "%s", cJSON_IsString(t) ? t->valuestring : "插件");

    cJSON *url = cJSON_GetObjectItem(root, "地址");
    if (!cJSON_IsString(url)) url = cJSON_GetObjectItem(root, "url");
    snprintf(k->url, sizeof(k->url), "%s", cJSON_IsString(url) ? url->valuestring : "");

    cJSON *to = cJSON_GetObjectItem(root, "超时");
    if (to) {
        if (!cJSON_IsNumber(to) || to->valueint <= 0 || to->valuedouble != to->valueint)
            snprintf(k->config_error, sizeof(k->config_error), "超时必须是正整数秒数");
        else k->timeout = to->valueint;
    }

    /* 分组 */
    cJSON *g = cJSON_GetObjectItem(root, "分组");
    if (!g) g = cJSON_GetObjectItem(root, "groups");
    k->groups[0] = '\0';
    if (g && !cJSON_IsArray(g)) snprintf(k->config_error, sizeof(k->config_error), "分组必须是前缀数组");
    if (cJSON_IsArray(g)) {
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, g) {
            size_t used = strlen(k->groups);
            if (!cJSON_IsString(it) || !it->valuestring[0] || strlen(it->valuestring) >= 128 ||
                used + (used != 0) + strlen(it->valuestring) >= sizeof(k->groups)) {
                snprintf(k->config_error, sizeof(k->config_error), "分组前缀无效或过长");
                break;
            }
            if (used) k->groups[used++] = ',';
            size_t vlen = strlen(it->valuestring);
            memcpy(k->groups + used, it->valuestring, vlen + 1);   /* 上面已查过总长装得下 */
        }
    }

    /* 默认启用 */
    cJSON *de = cJSON_GetObjectItem(root, "默认启用");
    if (cJSON_IsBool(de)) k->default_on = cJSON_IsTrue(de) ? 1 : 0;

    /* 插件命令 */
    cJSON *cmd = cJSON_GetObjectItem(root, "命令");
    if (!cmd) cmd = cJSON_GetObjectItem(root, "command");
    if (cJSON_IsString(cmd)) {
        if (strlen(cmd->valuestring) >= sizeof(k->command))
            snprintf(k->config_error, sizeof(k->config_error), "插件命令过长");
        else snprintf(k->command, sizeof(k->command), "%s", cmd->valuestring);
    } else if (cJSON_IsArray(cmd)) {
        StrBuf sb;
        sb_init(&sb);
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, cmd) {
            if (!cJSON_IsString(it)) {
                snprintf(k->config_error, sizeof(k->config_error), "命令数组必须由字符串组成");
                break;
            }
            if (sb.len) sb_append(&sb, " ");
            sb_append(&sb, it->valuestring);
        }
        if (sb.len >= sizeof(k->command)) snprintf(k->config_error, sizeof(k->config_error), "插件命令过长");
        else snprintf(k->command, sizeof(k->command), "%s", sb.data ? sb.data : "");
        sb_free(&sb);
    }

    cJSON *params = cJSON_GetObjectItem(root, "参数");
    if (!params) params = cJSON_GetObjectItem(root, "parameters");
    k->params = params ? cJSON_Duplicate(params, 1) : NULL;

    if (t && !cJSON_IsString(t))
        snprintf(k->config_error, sizeof(k->config_error), "类型必须是字符串");
    else if (!strcmp(k->type, "mcp")) {
        if (!cJSON_IsString(url) || strlen(url->valuestring) >= sizeof(k->url) ||
            (strncmp(k->url, "http://", 7) && strncmp(k->url, "https://", 8)))
            snprintf(k->config_error, sizeof(k->config_error), "MCP 配置需要有效的 HTTP(S) 地址");
    } else if (!strcmp(k->type, "插件")) {
        if (!k->command[0] && !k->config_error[0])
            snprintf(k->config_error, sizeof(k->config_error), "配置里没有命令");
        if (params && (!cJSON_IsObject(params) || !k->params))
            snprintf(k->config_error, sizeof(k->config_error), "插件参数必须是有效的 JSON Schema 对象");
    } else if (strcmp(k->type, "内置")) {
        snprintf(k->config_error, sizeof(k->config_error), "不认识的类型：%s", k->type);
    }
    if (de && !cJSON_IsBool(de))
        snprintf(k->config_error, sizeof(k->config_error), "默认启用必须是布尔值");
    cJSON_Delete(root);
    return k->config_error[0] ? -1 : 0;
}

/* ============================================================
 * 扫描
 * ============================================================ */

/* JSON 记录显式的开、关。首次写入时从旧版每行一个包名的启用清单迁移。 */
static cJSON *read_choices(const Config *cfg) {
    char *path = path_join(cfg->workspace, "配置/工具包状态.json");
    errno = 0;
    char *text = read_file(path, NULL);
    int missing = errno == ENOENT;
    free(path);
    if (text) {
        cJSON *choices = cJSON_ParseWithOpts(text, NULL, 1);
        free(text);
        if (cJSON_IsObject(choices)) {
            cJSON *item;
            cJSON_ArrayForEach(item, choices) if (!cJSON_IsBool(item)) break;
            if (!item) return choices;
        }
        cJSON_Delete(choices);
        return NULL;
    }
    if (!missing) return NULL;
    cJSON *choices = cJSON_CreateObject();
    path = path_join(cfg->workspace, "配置/工具包启用.txt");
    errno = 0;
    text = read_file(path, NULL);
    missing = errno == ENOENT;
    free(path);
    if (!text && !missing) { cJSON_Delete(choices); return NULL; }
    if (text) {
        char *save = NULL;
        for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *name = str_trim_inplace(line);
            if (*name && !cJSON_GetObjectItemCaseSensitive(choices, name) &&
                !cJSON_AddBoolToObject(choices, name, 1)) {
                cJSON_Delete(choices); choices = NULL; break;
            }
        }
        free(text);
    }
    return choices;
}

static int save_choice(const Config *cfg, const char *name, int enabled) {
    cJSON *choices = read_choices(cfg);
    if (!choices) return 0;
    cJSON_DeleteItemFromObjectCaseSensitive(choices, name);
    char *text = cJSON_AddBoolToObject(choices, name, enabled) ? cJSON_PrintUnformatted(choices) : NULL;
    cJSON_Delete(choices);
    if (!text) return 0;
    char *path = path_join(cfg->workspace, "配置/工具包状态.json");
    char *tmp = path_join(cfg->workspace, "配置/.工具包状态.XXXXXX");
    int fd = mkstemp(tmp), ok = 0;
    if (fd >= 0) {
        FILE *fp = fdopen(fd, "w");
        if (fp) {
            int written = fputs(text, fp);
            ok = fclose(fp) == 0 && written >= 0 && rename(tmp, path) == 0;
        } else close(fd);
        if (!ok) unlink(tmp);
    }
    free(path); free(tmp); free(text);
    return ok;
}

void kits_scan(const Config *cfg) {

    /* 清理旧的 */
    for (int i = 0; i < g_kit_count; i++) {
        if (g_kits[i].tools) cJSON_Delete(g_kits[i].tools);
        if (g_kits[i].params) cJSON_Delete(g_kits[i].params);
    }
    memset(g_kits, 0, sizeof(g_kits));
    g_kit_count = 0;

    char *root = path_join(cfg->workspace, "工具包");
    char **names = NULL;
    int n = 0;
    if (list_dir(root, &names, &n) != 0) {
        free(root);
        return;
    }

    /* 排序 */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (strcmp(names[i], names[j]) > 0) {
                char *t = names[i]; names[i] = names[j]; names[j] = t;
            }

    cJSON *choices = read_choices(cfg);
    for (int i = 0; i < n && g_kit_count < MAX_KITS; i++) {
        char *dir = path_join(root, names[i]);
        if (!dir_exists(dir)) { free(dir); continue; }

        Kit *k = &g_kits[g_kit_count];
        解析包(k, cfg);
        snprintf(k->dir, sizeof(k->dir), "%s", dir);
        snprintf(k->dirname, sizeof(k->dirname), "%s", names[i]);
        free(dir);

        /* 说明书 */
        char *doc = path_join(k->dir, "说明书.md");
        char buf[256];

        取frontmatter(doc, "名称", buf, sizeof(buf));
        snprintf(k->name, sizeof(k->name), "%s", buf[0] ? buf : k->dirname);

        取frontmatter(doc, "一句话", buf, sizeof(buf));
        snprintf(k->one_line, sizeof(k->one_line), "%s", buf);

        取frontmatter(doc, "默认启用", buf, sizeof(buf));
        if (buf[0]) k->default_on = config_parse_bool(buf, 0);

        free(doc);

        读配置json(k);

        cJSON *choice = cJSON_GetObjectItemCaseSensitive(choices, k->name);
        if (!choices && !k->config_error[0])
            snprintf(k->config_error, sizeof(k->config_error), "工具包启用状态配置损坏或不可读");
        k->enabled = !k->config_error[0] && (choice ? cJSON_IsTrue(choice) : k->default_on);

        g_kit_count++;
    }

    cJSON_Delete(choices);
    free_list(names, n);
    free(root);
}

/* ============================================================
 * 找包
 * ============================================================ */

static Kit *找包(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_kit_count; i++) {
        if (!strcmp(g_kits[i].name, name) || !strcmp(g_kits[i].dirname, name)) {
            return &g_kits[i];
        }
    }
    return NULL;
}

/* ============================================================
 * 加载 / 卸载
 * ============================================================ */

/* 工具名前缀匹配*/
static int 属于分组(const char *tool_name, const char *groups) {
    if (!groups || !*groups) return 1;   /* 没配分组 = 全要 */
    const char *p = groups;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len > 0) {
            char prefix[128];
            size_t cp = len < sizeof(prefix) - 1 ? len : sizeof(prefix) - 1;
            memcpy(prefix, p, cp);
            prefix[cp] = '\0';
            char *t = str_trim_inplace(prefix);
            if (*t && str_starts(tool_name, t)) return 1;
        }
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

#include <time.h>
/* 单调秒，用于退避 */
static double 单调秒(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int 加载包(Kit *k, char *msg, size_t msglen);

/*
 * 按需重连：启用着但还没工具（服务没起来 / 掉线过），就自己再握一次手。
 * 退避：3s、6s、12s…封顶 60s，避免服务没开时每轮都卡在这。
 */
static int 确保已加载(Kit *k) {
    if (!k || !k->enabled || k->config_error[0]) return 0;
    if (k->tools) return 1;

    double 现在 = 单调秒();
    if (getenv("MXY_KIT_LOG")) {
        FILE *lf = fopen(getenv("MXY_KIT_LOG"), "a");
        if (lf) { fprintf(lf, "尝试 %s enabled=%d default=%d fail=%d\n",
                          k->name, k->enabled, k->default_on, k->失败次数); fclose(lf); }
    }
    if (k->失败次数) {
        double 等 = k->失败次数 >= 6 ? 60.0 : 3.0 * (1 << (k->失败次数 - 1));
        if (现在 - k->上次尝试 < 等) return 0;
    }

    char msg[512];
    if (加载包(k, msg, sizeof(msg))) {
        k->失败次数 = 0;
        k->load_error[0] = '\0';
        k->enabled = 1;
        return 1;
    }
    if (k->失败次数 < 6) k->失败次数++;
    k->上次尝试 = 单调秒();
    if (getenv("MXY_KIT_LOG")) {
        FILE *lf = fopen(getenv("MXY_KIT_LOG"), "a");
        if (lf) { fprintf(lf, "失败 %s: %s\n", k->name, msg); fclose(lf); }
    }
    snprintf(k->load_error, sizeof(k->load_error), "%.*s", (int)sizeof(k->load_error) - 1, msg);
    return 0;
}

static int 加载包(Kit *k, char *msg, size_t msglen) {
    if (!strcmp(k->type, "mcp")) {
        char err[512] = {0};
        cJSON *tools = mcp_list_tools(k->url, k->timeout, err, sizeof(err));
        if (!tools) {
            snprintf(msg, msglen, "连不上：%s", err);
            return 0;
        }

        int 总 = cJSON_GetArraySize(tools);
        cJSON *keep = cJSON_CreateArray();
        cJSON *t = NULL;
        cJSON_ArrayForEach(t, tools) {
            cJSON *nm = cJSON_GetObjectItem(t, "name");
            if (!cJSON_IsString(nm)) continue;
            if (!属于分组(nm->valuestring, k->groups)) continue;
            cJSON_AddItemToArray(keep, cJSON_Duplicate(t, 1));
        }
        cJSON_Delete(tools);

        k->tools = keep;
        k->enabled = 1;
        snprintf(msg, msglen, "加载 %d 个工具（共 %d 个）",
                 cJSON_GetArraySize(keep), 总);
        return 1;
    }

    if (!strcmp(k->type, "插件")) {
        if (!k->command[0]) {
            snprintf(msg, msglen, "配置里没有命令");
            return 0;
        }
        /* 造一个工具定义 */
        cJSON *arr = cJSON_CreateArray();
        cJSON *tool = cJSON_CreateObject();
        cJSON_AddStringToObject(tool, "name", k->name);
        cJSON_AddStringToObject(tool, "description",
                                k->one_line[0] ? k->one_line : k->name);
        cJSON_AddItemToObject(tool, "inputSchema",
                              k->params ? cJSON_Duplicate(k->params, 1) : cJSON_CreateObject());
        cJSON_AddItemToArray(arr, tool);
        k->tools = arr;
        k->enabled = 1;
        snprintf(msg, msglen, "加载 1 个工具");
        return 1;
    }

    if (!strcmp(k->type, "内置")) {
        k->tools = cJSON_CreateArray();
        k->enabled = 1;
        snprintf(msg, msglen, "内置能力");
        return 1;
    }

    snprintf(msg, msglen, "不认识的类型：%s", k->type);
    return 0;
}

int kits_enable(const Config *cfg, const char *name, char **msg) {
    (void)cfg;
    *msg = NULL;
    Kit *k = 找包(name);
    if (!k) {
        *msg = str_dup("没有这个工具包");
        return 0;
    }
    if (k->config_error[0]) {
        *msg = str_dup(k->config_error);
        return 0;
    }
    if (!save_choice(cfg, k->name, 1)) {
        *msg = str_dup("保存启用状态失败");
        return 0;
    }
    k->enabled = 1;
    if (确保已加载(k)) {
        *msg = str_dup("已启用");
        return 1;
    }
    *msg = str_dup(k->load_error);
    return 0;
}

int kits_disable(const Config *cfg, const char *name, char **msg) {
    (void)cfg;
    *msg = NULL;
    Kit *k = 找包(name);
    if (!k) {
        *msg = str_dup("没有这个工具包");
        return 0;
    }
    if (!save_choice(cfg, k->name, 0)) {
        *msg = str_dup("保存停用状态失败");
        return 0;
    }
    cJSON_Delete(k->tools); k->tools = NULL;
    k->enabled = 0;
    k->失败次数 = 0;
    k->load_error[0] = '\0';
    *msg = str_dup("已停用");
    return 1;
}

void kits_load_default(const Config *cfg) {
    (void)cfg;
    for (int i = 0; i < g_kit_count; i++) {
        确保已加载(&g_kits[i]);
    }
}

/* ============================================================
 * 查询与执行
 * ============================================================ */

static Kit *找工具所在包(const char *name) {
    for (int i = 0; i < g_kit_count; i++) {
        if (!g_kits[i].enabled) continue;
        if (!g_kits[i].tools && !确保已加载(&g_kits[i])) continue;
        cJSON *t = NULL;
        cJSON_ArrayForEach(t, g_kits[i].tools) {
            cJSON *nm = cJSON_GetObjectItem(t, "name");
            if (cJSON_IsString(nm) && !strcmp(nm->valuestring, name)) return &g_kits[i];
        }
    }
    return NULL;
}

int kits_has_tool(const Config *cfg, const char *tool_name) {
    (void)cfg;
    return 找工具所在包(tool_name) != NULL;
}

char *kits_run_tool(const Config *cfg, const char *tool_name, cJSON *args) {
    (void)cfg;
    Kit *k = 找工具所在包(tool_name);
    if (!k) return str_dup("没有这个工具");
    if (!k->tools) 确保已加载(k);

    if (!strcmp(k->type, "mcp")) {
        /* 找这个工具的 schema */
        cJSON *schema = NULL;
        cJSON *t = NULL;
        cJSON_ArrayForEach(t, k->tools) {
            cJSON *nm = cJSON_GetObjectItem(t, "name");
            if (cJSON_IsString(nm) && !strcmp(nm->valuestring, tool_name)) {
                schema = cJSON_GetObjectItem(t, "inputSchema");
                break;
            }
        }
        int 掉线 = 0;
        char *r = mcp_call_tool_status(k->url, k->timeout, tool_name, args, schema, &掉线);
        if (掉线) {
            /*
             * 掉线了：把工具表作废，下一轮建工具定义时会自动重新握手。
             * 不退避太久，用户不需要手动 enable。
             */
            if (k->tools) { cJSON_Delete(k->tools); k->tools = NULL; }
            k->enabled = 1;
            k->失败次数 = 1;
            k->上次尝试 = 单调秒();
            snprintf(k->load_error, sizeof(k->load_error), "%s", r ? r : "MCP 传输失败");
        }
        return r;
    }

    if (!strcmp(k->type, "插件")) {
        /* 跑子进程：当前目录是包目录，stdin 传参数 JSON */
        StrBuf full;
        sb_init(&full);
        char *qdir = sh_quote(k->dir);
        sb_printf(&full, "cd %s && ", qdir);
        free(qdir);

        char *json = args ? cJSON_PrintUnformatted(args) : str_dup("{}");
        char *qj = sh_quote(json ? json : "{}");
        char *qcmd = sh_quote(k->command);
        sb_printf(&full, "printf '%%s\\n' %s | timeout %d sh -c %s 2>&1",
                  qj, k->timeout, qcmd);
        free(json);
        free(qj);
        free(qcmd);

        FILE *fp = popen(full.data, "r");
        sb_free(&full);
        if (!fp) return str_dup("启动插件失败");

        StrBuf out;
        sb_init(&out);
        char buf[4096];
        size_t n;
        /* 多留一个字节用于 UTF-8 边界判断。继续排空以便插件正常完成。 */
        const size_t limit = 30000;
        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
            size_t left = limit + 1 - out.len;
            sb_append_len(&out, buf, n < left ? n : left);
        }
        int read_error = ferror(fp);
        int status = pclose(fp);
        if (out.len > limit) {
            out.len = utf8_safe_len(out.data, limit);
            out.data[out.len] = '\0';
            sb_append(&out, "\n...（插件输出已截断）");
        }
        if (read_error || status == -1 || !WIFEXITED(status) || WEXITSTATUS(status))
            sb_printf(&out, "\n[插件执行失败，退出码 %d]",
                      status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1);

        if (out.len == 0) { sb_free(&out); return str_dup("（插件无输出）"); }
        return sb_take(&out);
    }

    return str_dup("这个工具包没有可执行的能力");
}

char *kits_tool_schema(const char *tool_name) {
    Kit *k = 找工具所在包(tool_name);
    if (!k) return NULL;
    if (!k->tools) 确保已加载(k);
    if (!k->tools) return NULL;

    cJSON *t = NULL;
    cJSON_ArrayForEach(t, k->tools) {
        cJSON *nm = cJSON_GetObjectItem(t, "name");
        if (cJSON_IsString(nm) && !strcmp(nm->valuestring, tool_name)) {
            cJSON *sc = cJSON_GetObjectItem(t, "inputSchema");
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "name", tool_name);
            cJSON *ds = cJSON_GetObjectItem(t, "description");
            cJSON_AddStringToObject(o, "description",
                                    cJSON_IsString(ds) ? ds->valuestring : "");
            cJSON_AddItemToObject(o, "parameters",
                                  sc ? cJSON_Duplicate(sc, 1) : cJSON_CreateObject());
            char *js = cJSON_PrintUnformatted(o);
            cJSON_Delete(o);
            return js;
        }
    }
    return NULL;
}

cJSON *kits_tool_definitions(const Config *cfg) {
    (void)cfg;
    cJSON *arr = cJSON_CreateArray();

    for (int i = 0; i < g_kit_count; i++) {
        if (!g_kits[i].enabled) continue;
        if (!g_kits[i].tools && !确保已加载(&g_kits[i])) continue;
        cJSON *t = NULL;
        cJSON_ArrayForEach(t, g_kits[i].tools) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "type", "function");
            cJSON *fn = cJSON_CreateObject();

            cJSON *nm = cJSON_GetObjectItem(t, "name");
            cJSON_AddStringToObject(fn, "name", cJSON_IsString(nm) ? nm->valuestring : "");

            cJSON *desc = cJSON_GetObjectItem(t, "description");
            const char *ds = cJSON_IsString(desc) ? desc->valuestring : "";
            char 短[210];
            char *短safe = utf8_truncate_dup(ds, 200);
            snprintf(短, sizeof(短), "%s", 短safe);
            free(短safe);
            cJSON_AddStringToObject(fn, "description", 短);

            cJSON *sc = cJSON_GetObjectItem(t, "inputSchema");
            cJSON_AddItemToObject(fn, "parameters",
                                  sc ? cJSON_Duplicate(sc, 1) : cJSON_CreateObject());

            cJSON_AddItemToObject(item, "function", fn);
            cJSON_AddItemToArray(arr, item);
        }
    }
    return arr;
}

/* ============================================================
 * 索引与列表
 * ============================================================ */

char *kits_index_text(const Config *cfg) {
    (void)cfg;
    if (g_kit_count == 0) return str_dup("");

    StrBuf 已开, 未开;
    sb_init(&已开);
    sb_init(&未开);

    for (int i = 0; i < g_kit_count; i++) {
        StrBuf *target = g_kits[i].enabled ? &已开 : &未开;
        sb_printf(target, "  · %s —— %s\n", g_kits[i].name,
                  g_kits[i].one_line[0] ? g_kits[i].one_line : "（没写说明）");
    }

    StrBuf out;
    sb_init(&out);
    sb_append(&out, "## 可用工具包\n\n");

    if (已开.len) {
        sb_append(&out, "已启用：\n");
        sb_append(&out, 已开.data);
        sb_append(&out, "\n");
    }
    if (未开.len) {
        sb_append(&out, "未启用（需要时自己启用）：\n");
        sb_append(&out, 未开.data);
        sb_append(&out, "\n");
    }

    sb_append(&out, "要用某个工具包时：\n");
    sb_append(&out, "  1. 先读 工具包/<名字>/说明书.md，了解它有什么能力\n");
    sb_append(&out, "  2. 调用「管理工具包」action=enable name=包名\n");
    sb_append(&out, "  3. 用完后调用「管理工具包」action=disable name=包名 释放上下文\n\n");
    sb_append(&out, "不要凭猜测调用工具，先看说明书。\n");

    sb_free(&已开);
    sb_free(&未开);
    return sb_take(&out);
}

char *kits_list_text(const Config *cfg) {
    (void)cfg;
    StrBuf sb;
    sb_init(&sb);

    if (g_kit_count == 0) {
        sb_append(&sb, "还没有工具包。往 工具包/ 目录里放一个就能用。");
        return sb_take(&sb);
    }

    sb_printf(&sb, "工具包（%d 个）：\n", g_kit_count);
    for (int i = 0; i < g_kit_count; i++) {
        sb_printf(&sb, "  · %s [%s] %s\n", g_kits[i].name,
                  g_kits[i].enabled ? "已启用" : "未启用",
                  g_kits[i].one_line[0] ? g_kits[i].one_line : "（没写说明）");
        sb_printf(&sb, "      类型 %s   说明书 工具包/%s/说明书.md\n",
                  g_kits[i].type, g_kits[i].dirname);
        const char *error = g_kits[i].config_error[0] ? g_kits[i].config_error : g_kits[i].load_error;
        if (*error) sb_printf(&sb, "      ⚠ %s\n", error);
    }
    return sb_take(&sb);
}

void kits_shutdown(void) {
    mcp_clear_sessions();
    for (int i = 0; i < g_kit_count; i++) {
        if (g_kits[i].tools) { cJSON_Delete(g_kits[i].tools); g_kits[i].tools = NULL; }
        if (g_kits[i].params) { cJSON_Delete(g_kits[i].params); g_kits[i].params = NULL; }
    }
    g_kit_count = 0;
}
