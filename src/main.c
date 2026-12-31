/*
 * main.c —— 入口
 *
 * 用法：
 *   mxy                启动界面
 *   mxy --检查          只检查配置
 *   mxy --工作区 路径    临时指定工作区
 * 本文件主要函数：
 *   main     命令行入口，分派各种参数
 *   统计     mxy --统计 固定开销统计
 *   自检     mxy --检查 配置自检
 *   建目录树 首次建工作区目录
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config.h"
#include "core.h"
#include "compress.h"
#include "kits.h"
#include "memory.h"
#include "skills.h"
#include "tools.h"
#include "term.h"
#include "ui.h"
#include "util.h"
#include "version.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>


/* ---------- 非交互模式：给脚本/定时任务用 ---------- */
static int g_json_mode = 0;      /* -p --json：只输出一个 JSON 对象 */
static cJSON *g_json_tools = NULL;   /* 本次调用过的工具 */

static void json_记工具(const char *name, const char *summary) {
    if (!g_json_mode) return;
    if (!g_json_tools) g_json_tools = cJSON_CreateArray();
    cJSON *it = cJSON_CreateObject();
    cJSON_AddStringToObject(it, "name", name ? name : "");
    cJSON_AddStringToObject(it, "summary", summary ? summary : "");
    cJSON_AddItemToArray(g_json_tools, it);
}

static void 批on_text(const char *who, const char *text, void *ud) {
    (void)ud;
    if (g_json_mode) { json_记工具(who, text); return; }
    printf("%s: %s\n", who, text ? text : "");
    fflush(stdout);
}
static void 批on_tool(const char *name, const char *summary, void *ud) {
    (void)ud;
    json_记工具(name, summary);
    if (g_json_mode) return;
    printf("[工具] %s  %s\n", name, summary ? summary : "");
    fflush(stdout);
}
static void 批on_tool_result(const char *name, const char *result, void *ud) {
    (void)ud;
    if (g_json_mode) return;
    char *短 = utf8_truncate_dup(result ? result : "", 800);
    printf("[结果] %s: %s\n", name, 短);
    free(短);
    fflush(stdout);
}
static int 批confirm(const char *name, const char *detail, void *ud) {
    (void)ud;
    (void)detail;
    if (!g_json_mode) printf("[跳过] %s 需要用户确认，当前为非交互模式\n", name);
    return -2;
}

/* -p 要接上的历史会话 id（--resume 给的，或 --continue 挑出来的） */
static char g_续接sid[256] = {0};

static int 一次性(Config *cfg, const char *prompt) {
    if (!prompt || !*prompt) { printf("没有输入\n"); return 1; }

    /*
     * 8.4.44：Scout 子进程用 MXY_READONLY=1 起 mxy -p，整轮只能读不能写。
     * 非交互模式本来就不做确认（批confirm 一律拒绝），但那是“拒绝”，
     * 模型会反复试；这里直接把写类工具从工具表里摘掉，省轮次。
     */
    {
        const char *ro = getenv("MXY_READONLY");
        if (ro && *ro && config_parse_bool(ro, 0)) {
            core_set_readonly(1);
            if (!g_json_mode) printf("[只读] 本进程只允许 读文件/列目录/搜内容/取网页/只读命令\n");
        }
    }

    tools_load_plugins(cfg);
    kits_scan(cfg);
    kits_load_default(cfg);

    SessionCallbacks cb = {0};
    cb.on_text = 批on_text;
    cb.on_tool = 批on_tool;
    cb.on_tool_result = 批on_tool_result;
    cb.confirm = 批confirm;
    cb.ud = cfg;

    Session *s = session_new(cfg, cb);
    if (!s) { printf("建会话失败\n"); return 2; }

    /* 9.1.6 --resume <sid> / --continue：接着上次那个会话说 */
    if (g_续接sid[0]) {
        char 目标[256] = {0};
        if (!strcmp(g_续接sid, "@最新")) {
            /* --continue：列表里第一条就是最新的 */
            cJSON *list = memory_list_sessions(cfg);
            cJSON *it = cJSON_GetArrayItem(list, 0);
            cJSON *sid = it ? cJSON_GetObjectItem(it, "sid") : NULL;
            if (cJSON_IsString(sid)) snprintf(目标, sizeof(目标), "%s", sid->valuestring);
            cJSON_Delete(list);
            if (!目标[0]) { printf("没有历史会话可续\n"); session_free(s); return 2; }
        } else {
            snprintf(目标, sizeof(目标), "%s", g_续接sid);
        }
        if (session_load(s, 目标) != 0) {
            printf("接不上会话 %s（读不到或已删）\n", 目标);
            session_free(s);
            return 2;
        }
        if (!g_json_mode) printf("[续接] %s  %s\n", s->sid, s->title);
    }

    /* 静默收集正文：json 模式只输出一个对象 */
    StrBuf 正文;
    sb_init(&正文);
    hooks_reset_retry();
    int rc = session_send(s, prompt);

    /* -p 下钩子是异步的；先等它们跑完，退出码 99 才来得及生效。 */
    if (g_hooks_enabled) {
        hooks_wait();
        char 续[4096];
        if (hooks_take_retry(续, sizeof(续))) {
            printf("[自动续] %s\n", 续);
            fflush(stdout);
            rc = session_send(s, 续);
            hooks_wait();
        }
    }

    /* 取最后一条助手消息作为回复 */
    const char *回复 = "";
    if (s->messages) {
        for (int i = cJSON_GetArraySize(s->messages) - 1; i >= 0; i--) {
            cJSON *m = cJSON_GetArrayItem(s->messages, i);
            cJSON *r = cJSON_GetObjectItem(m, "role");
            if (!cJSON_IsString(r) || strcmp(r->valuestring, "assistant")) continue;
            cJSON *c = cJSON_GetObjectItem(m, "content");
            if (cJSON_IsString(c) && c->valuestring && *c->valuestring) { 回复 = c->valuestring; break; }
        }
    }

    int 退出码 = rc == 0 ? 0 : 1;
    if (rc != 0) 退出码 = 3;   /* 网络/传输类失败 */

    if (g_json_mode) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", rc == 0);
        cJSON_AddStringToObject(o, "session", s->sid);
        cJSON_AddStringToObject(o, "title", s->title);
        cJSON_AddStringToObject(o, "reply", 回复);
        cJSON_AddNumberToObject(o, "turn", s->已用轮数);
        if (g_json_tools) cJSON_AddItemToObject(o, "tools", g_json_tools);
        else cJSON_AddItemToObject(o, "tools", cJSON_CreateArray());
        g_json_tools = NULL;
        cJSON *usage = cJSON_CreateObject();
        cJSON_AddNumberToObject(usage, "input", s->输入);
        cJSON_AddNumberToObject(usage, "output", s->输出);
        cJSON_AddNumberToObject(usage, "cached", s->缓存);
        cJSON_AddItemToObject(o, "usage", usage);
        cJSON_AddNumberToObject(o, "ms", (double)(s->耗时 * 1000.0));
        char *js = cJSON_PrintUnformatted(o);
        printf("%s\n", js ? js : "{}");
        cJSON_free(js);
        cJSON_Delete(o);
    }

    session_free(s);
    sb_free(&正文);
    return 退出码;
}

/* --工具：把当前工具表列出来，顺便看占多少 token */
static void 列工具(Config *cfg) {
    tools_load_plugins(cfg);
    kits_scan(cfg);
    kits_load_default(cfg);
    /*
     * 用和真实请求同一个函数，保证「--工具 报的字节数」= 「--统计 的
     * 工具定义」= 「实际发出去的」。老版本这里额外把工具包工具全塞进来，
     * 而请求时只在 ≤5 个才内联，于是两个命令的数字永远对不上。
     */
    cJSON *defs = 建工具定义();
    char *js = defs ? cJSON_PrintUnformatted(defs) : NULL;
    int n = defs ? cJSON_GetArraySize(defs) : 0;

    printf("工具表（%d 个，约 %d 字节 ≈ %d token）\n\n",
           n, js ? (int)strlen(js) : 0, js ? (int)strlen(js) / 3 : 0);

    for (int i = 0; i < n; i++) {
        cJSON *it = cJSON_GetArrayItem(defs, i);
        cJSON *fn = cJSON_GetObjectItem(it, "function");
        cJSON *nm = cJSON_GetObjectItem(fn, "name");
        cJSON *ds = cJSON_GetObjectItem(fn, "description");
        char *s1 = fn ? cJSON_PrintUnformatted(fn) : NULL;
        char *短 = utf8_truncate_dup(cJSON_IsString(ds) ? ds->valuestring : "", 60);
        printf("  %-12s %5d B  %s\n", cJSON_IsString(nm) ? nm->valuestring : "?",
               s1 ? (int)strlen(s1) : 0, 短);
        free(短); free(s1);
    }
    free(js);
    cJSON_Delete(defs);
    printf("\n说明：这 %d 个是每轮都随请求发出去的（命中前缀缓存后几乎不花钱）；\n"
           "工具包(MCP)的工具只在启用后加进来，属于按需。\n", n);
}

/* --自检：不联网地摸一遍配置、目录、插件、工具包、会话文件 */
static int 自检(Config *cfg) {
    int 问题 = 0;
    char 错误[2048];

    printf("MXY 自检\n\n");

    int c = config_check(cfg, 错误, sizeof(错误));
    printf("%-14s %s\n", "配置", c ? "有问题" : "通过");
    if (c) { printf("%s\n", 错误); 问题++; }

    const char *目录[] = {"配置", "skills", "plugins", "工具包", ".会话", NULL};
    for (int i = 0; 目录[i]; i++) {
        char *d = path_join(cfg->workspace, 目录[i]);
        int 有 = dir_exists(d);
        if (!有) { printf("%-14s 缺（会自动建）\n", 目录[i]); }
        free(d);
    }

    tools_load_plugins(cfg);
    printf("%-14s %d 个\n", "插件", tools_plugin_count());

    kits_scan(cfg);
    {
        char *kt = kits_list_text(cfg);
        if (kt) {
            printf("%-14s\n%s", "工具包", kt);
            free(kt);
        }
    }

    /*
     * 会话检查。
     *
     * 以前直接 memory_load_version() 裸读，于是刚跑完 mxy -p 立刻自检
     * 会稳定误报「会话损坏」：那个进程还在写，文件大小和 mtime 已经变了，
     * memory_load_version() 里的 same_version() 判定前后不一致就返回 NULL。
     * 现在改成加锁读（memory_load_locked），读到的一定是完整快照。
     */
    /*
     * 先清残留锁，再查会话 —— 顺序不能反。
     * 查会话时 memory_load_locked() 会把自己进程的 pid 写进 .lock，
     * 若先查后清，清理阶段看到「pid 还活着」就一个都不会删。
     */
    {
        int 活 = 0;
        int 清 = memory_prune_locks(cfg, &活);
        if (清 > 0) printf("%-14s 清理残留 %d 个（仍在用 %d 个）\n", "锁文件", 清, 活);
    }

    char *sd = path_join(cfg->workspace, ".会话");
    char **names = NULL;
    int n = 0;
    if (list_dir(sd, &names, &n) == 0) {
        int 坏 = 0, 好 = 0;
        for (int i = 0; i < n; i++) {
            if (!str_ends(names[i], ".json")) continue;
            char *sid = str_dup_n(names[i], strlen(names[i]) - 5);
            cJSON *root = sid ? memory_load_locked(cfg, sid, NULL) : NULL;
            if (root) 好++; else { 坏++; printf("  会话损坏：%s\n", names[i]); }
            if (root) cJSON_Delete(root);
            free(sid);
        }
        printf("%-14s 好 %d / 坏 %d\n", "会话", 好, 坏);
        if (坏) 问题++;
        free_list(names, n);
    }

    free(sd);

    printf("\n%s\n", 问题 ? "发现问题，见上。" : "自检通过。");
    return 问题;
}

/*
 * --内核：报告「现在跑的到底是哪个内核」，给排查用。
 *
 * 这个命令是只读的：只 stat / 读文件，不写任何东西。
 * 内核本体受 KERNEL_LOCK 保护，AI 能看不能改，所以这里把可看的信息一次列全。
 */
static void 内核信息(Config *cfg) {
    char self[1024];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) self[n] = '\0';
    else snprintf(self, sizeof(self), "%s", "（读不到 /proc/self/exe）");

    struct stat st;
    int 有 = stat(self, &st) == 0;

    /* FNV-1a 指纹：不是加密哈希，只用来区分两个编译产物是不是同一个 */
    unsigned long long 指纹 = 1469598103934665603ULL;
    size_t 读字节 = 0;
    FILE *f = 有 ? fopen(self, "rb") : NULL;
    if (f) {
        unsigned char buf[65536];
        size_t k;
        while ((k = fread(buf, 1, sizeof(buf), f)) > 0) {
            for (size_t i = 0; i < k; i++) { 指纹 ^= buf[i]; 指纹 *= 1099511628211ULL; }
            读字节 += k;
        }
        fclose(f);
    }

    printf("MXY 内核信息\n\n");
    printf("  版本      %s\n", MXY_VERSION);
    printf("  接口版本  2\n");
    printf("  路径      %s\n", self);
    if (有) {
        printf("  大小      %lld 字节\n", (long long)st.st_size);
        char ts[64];
        struct tm *tm = localtime(&st.st_mtime);
        if (tm) {
            strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", tm);
            printf("  修改时间  %s\n", ts);
        }
        printf("  指纹      %016llx（%zu 字节参与计算）\n", 指纹, 读字节);
    }
    printf("  保护      KERNEL_LOCK = %s\n",
           cfg->kernel_lock ? "on（本体只读可看，写入被拦）" : "off（不拦）");
    printf("  配置      %s\n", cfg->config_path[0] ? cfg->config_path : "(未定位)");
    printf("  工作区    %s\n", cfg->workspace);
    printf("  模型      %s\n", cfg->model);
    printf("  端点      %s\n", cfg->endpoint);
    printf("  超时      连接 %d 秒 / 请求 %d 秒\n", cfg->connect_timeout, cfg->request_timeout);
    {
        char 钩子目录[MAX_PATH_LEN];
        hooks_path(cfg, 钩子目录, sizeof(钩子目录), "turn_end");
        char *斜杠 = strrchr(钩子目录, '/');
        if (斜杠) *斜杠 = '\0';
        printf("  钩子      %s（%s/，超时 %dms）\n",
               g_hooks_enabled ? "运行中可用" : "当前不触发（仅交互模式）",
               钩子目录[0] ? 钩子目录 : "(未配置)",
               cfg->hook_timeout);
    }
    printf("  入站      INBOX = %s\n", cfg->inbox_on ? "on" : "off");
    printf("  用量      %s/.mxy/usage.log（每次请求追加一行）\n",
           getenv("HOME") ? getenv("HOME") : "~");

    /* AI 要排查内核，先得知道源码在不在 */
    printf("\n  源码树    ");
    char 候选[1024];
    int 找到 = 0;
    snprintf(候选, sizeof(候选), "%s/03-临时/mxy-%s-src/src/core.c", cfg->workspace, MXY_VERSION);
    if (access(候选, R_OK) == 0) {
        printf("%s（可读）\n", 候选);
        找到 = 1;
    }
    if (!找到) {
        printf("(工作区里没有与当前版本同号的源码；源码在外部的开发机上)\n");
    }
    printf("\n  说明：内核本体受保护，AI 可以 ls / cat / grep / stat / strings 看，\n"
           "        但不能 cp / mv / sed -i / 重定向写入。要看源码请让维护者提供。\n");
}

/* --接口：把内核预留的全部扩展点一次列清楚 */
static void 接口(Config *cfg) {
    tools_load_plugins(cfg);
    kits_scan(cfg);
    kits_load_default(cfg);      /* 默认启用的工具包（含 MCP）在这里就连上 */

    /* 9.1.30：带 --json 时人类说明一行都不打，只留机读 JSON */
    if (!g_json_mode) {
    printf("MXY 内核接口清单（这些都不用改内核就能用）\n\n");

    printf("1. 插件    plugins/<目录>/plugin.json\n");
    printf("   已发现：%d 个\n", tools_plugin_count());
    printf("   字段：name / description / command / params / confirm\n");
    printf("   参数：环境变量 MXY_PLUGIN_ARGS（JSON）\n\n");

    printf("2. 工具包  工具包/<名字>/  （配置.json + 说明书.md）\n");
    char *k = kits_list_text(cfg);
    if (k) {
        const char *p = k;
        while (*p) { putchar(*p++); }
        free(k);
    }
    printf("\n");

    printf("3. 技能    skills/\n");
    char *sk = skills_list_text(cfg);
    if (sk) { printf("%s", sk); free(sk); }
    printf("\n");

    printf("4. 配置    配置/config.txt（全部 KEY=值）、命令.txt、界面.txt\n");
    printf("5. 会话    .会话/<id>.json，原子写，可外部备份/重开\n");
    printf("6. 交接    05-交接/AGENTS.md，每 HANDOFF_EVERY 轮重读\n");
    printf("7. 提示词  配置/提示词.md、配置/指令说明书.txt\n\n");

    /* 8.4.19 新增：事件钩子、状态文件、入站 FIFO、json 输出 */
    printf("8. 事件钩子 <钩子目录>/<事件>.sh（存在且可执行才跑；目录/超时可配）\n");
    printf("   事件：turn_start  turn_end  turn_error  tool_before  tool_after  compress\n");
    printf("   环境：MXY_EVENT MXY_SESSION MXY_TITLE MXY_TURN\n");
    printf("         MXY_INPUT（本轮用户输入，2000 字）MXY_INPUT_FILE（全文）\n");
    printf("         MXY_REPLY MXY_REPLY_FILE MXY_TOOL_NAME MXY_TOOL_ARGS\n");
    printf("         MXY_ERROR（原文）MXY_ERROR_KIND（network/timeout/auth/ratelimit/\n");
    printf("         server/moderation/tls/endpoint/aborted/unknown）\n");
    printf("         MXY_CURL_CODE  MXY_HTTP_CODE  MXY_USAGE_FILE\n");
    printf("   回传：钩子 exit 99 = 自动再跑一轮（每条用户消息最多 1 次）；\n");
    printf("         续跑文本取 ~/.mxy/retry.txt 第一行，否则 MXY_RETRY_TEXT，否则「继续」\n");
    printf("   超时：HOOK_TIMEOUT 毫秒（默认 3000），到点内核强杀整个进程组\n");
    printf("   注：只在交互模式触发；mxy -p 需显式设 MXY_HOOKS=1\n\n");

    printf("9. 状态文件 ~/.mxy/state（每轮更新）\n");
    printf("   BUSY / SESSION / TITLE / TURN / MODEL / PID / UPDATED\n");
    printf("   用量出口 ~/.mxy/usage.log：每次请求返回追加一行 JSON（-p 也写）\n");
    printf("   {\"ts\",\"model\",\"prompt_tokens\",\"completion_tokens\","
           "\"cached_tokens\",\"reasoning_tokens\",\"turn\",\"session\"}\n");
    printf("   超过 10MB 滚动为 usage.log.1；钩子可用 MXY_USAGE_FILE 取路径\n\n");

    printf("10. 入站 FIFO ~/.mxy/inbox（写一行 = 一句用户输入，接当前会话）\n");
    printf("   echo \"看一下日志\" > ~/.mxy/inbox\n");
    printf("   只取最新一条：堆积的多行会被丢弃，不会连续跑多轮\n");
    printf("   可在 配置/config.txt 用 INBOX = off 整体关闭\n\n");

    printf("11. 结构化输出：mxy --json -p \"问题\"\n");
    printf("   返回 {ok,session,title,reply,turn,tools,usage,ms}\n\n");

    printf("命令行：--工作区/-w  --界面  --配置  --检查/-c  --测试  --统计\n");
    printf("        --接口  --内核  --自检  --工具  --版本/-v  --帮助/-h\n");
    printf("        -p/--一次性 \"问题\"  [--json]\n");
    printf("环境：MXY_CONFIG  MXY_DEBUG  MXY_KERNEL_UNLOCK  MXY_KIT_LOG  MXY_HOOKS\n\n");
    }

    if (g_json_mode) {
        /* 机读模式：外部脚本据此判断这版内核支持什么 */
        printf("{\"interface_version\":2,\"version\":\"%s\",\"capabilities\":["
               "\"plugins\",\"kits\",\"skills\",\"config\",\"session\",\"handoff\","
               "\"hook.turn_start\",\"hook.turn_end\",\"hook.turn_error\","
               "\"hook.tool_before\",\"hook.tool_after\",\"hook.compress\","
               "\"state_file\",\"inbox_fifo\",\"json_output\"]}\n", MXY_VERSION);
    }

    if (!g_json_mode)
        printf("内核保护：%s\n", cfg->kernel_lock ? "已开（改本体会被拦）" : "已关");
}

static void 打印用法(void) {
    printf("MXY —— 手机上的 AI 助手\n");
    printf("\n");
    printf("用法：\n");
    printf("  mxy                 启动\n");
    printf("  mxy --检查           只检查配置\n");
    printf("  mxy --配置 [文件]    用颜色看配置文件\n");
    printf("  mxy --测试           直接发一个最小请求，看服务端返回什么\n");
    printf("  mxy --统计           看每轮固定开销（系统提示词/工具/交接）\n");
    printf("  mxy --工作区 路径     临时指定工作区\n");
    printf("  mxy -p --resume 会话  接上指定的历史会话说（后面跟要说的话）\n");
    printf("  mxy -p --continue    接上最新的那个历史会话\n");
    printf("  mxy --版本           看版本\n");
    printf("\n");
    printf("进界面后的命令用斜杠开头，比如 /help\n");
}

/* 建工作区目录树 */
static void 建目录树(const char *workspace) {
    static const char *子目录[] = {
        "01-源码", "02-文档", "03-临时", "04-成品", "05-交接",
        "配置", "工具包", "skills", "plugins", ".会话",
    };
    mkdir_p(workspace);
    for (size_t i = 0; i < sizeof(子目录) / sizeof(子目录[0]); i++) {
        char *p = path_join(workspace, 子目录[i]);
        mkdir_p(p);
        free(p);
    }
}

/*
 * --配置：把 config.txt 用颜色打出来。
 * 纯文本文件本身没法带颜色，所以在终端里渲染一遍：
 *   分节标题 = 青色加粗    键名 = 黄色    值 = 绿色
 *   说明注释 = 灰色        没填的值 = 红色
 */
static void 显示配置(Config *c, const char *名字) {
    char path[MAX_PATH_LEN];
    if (名字 && *名字) {
        char dir[MAX_PATH_LEN];
        config_dir(c, dir, sizeof(dir));
        char *p2 = path_join(dir, 名字);
        snprintf(path, sizeof(path), "%s", p2);
        free(p2);
    } else {
        snprintf(path, sizeof(path), "%s", c->config_path);
    }

    char *content = read_file(path, NULL);
    if (!content) {
        printf("读不到配置文件：%s\n", path);
        return;
    }

    printf("\033[1;36m%s\033[0m\n\n", path);

    char *save = NULL;
    int 在注释块 = 0;   /* <!-- ... --> 之间 */
    for (char *line = strtok_r(content, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *s2 = str_trim_inplace(line);

        if (在注释块 || str_starts(s2, "<!--")) {
            printf("\033[90m%s\033[0m\n", s2);
            if (strstr(s2, "-->")) 在注释块 = 0;
            else 在注释块 = 1;
            continue;
        }

        if (*s2 == '#') {
            int 分节 = (strstr(s2, "===") || strstr(s2, "──") ||
                        strstr(s2, "填写区") || strstr(s2, "说明区") ||
                        strstr(s2, "说明") || strstr(s2, "规则") ||
                        strstr(s2, "命令") || strstr(s2, "目录"));
            if (分节) printf("\033[1;36m%s\033[0m\n", s2);
            else printf("\033[90m%s\033[0m\n", s2);
        } else if (*s2 == '>') {
            printf("\033[90m%s\033[0m\n", s2);
        } else if (strchr(s2, '=')) {
            char *eq = strchr(s2, '=');
            *eq = '\0';
            char *k = str_trim_inplace(s2);
            char *v = str_trim_inplace(eq + 1);

            printf("\033[33m%s\033[0m", k);
            printf(" = ");
            if (!*v) {
                printf("\033[1;31m（未填）\033[0m\n");
            } else if (!strcmp(k, "API_KEY")) {
                /* 密钥打码，防止截图泄露 */
                size_t n = strlen(v);
                if (n > 10) printf("\033[32m%.6s…%.4s\033[0m\n", v, v + n - 4);
                else printf("\033[32m%.2s…\033[0m\n", v);
            } else {
                printf("\033[32m%s\033[0m\n", v);
            }
        } else {
            printf("%s\n", s2);
        }
    }
    free(content);
}

/*
 * --测试：绕过 TUI，直接发一个最小请求，把服务端原始返回打出来。
 * 401/404/模型名不对这类问题，在这里一眼能看见。
 */
static int 测试连接(Config *c) {
    printf("接口：%s\n模型：%s\n请求中…\n\n", c->endpoint, c->model);
    fflush(stdout);
    return llm_diagnose(c);
}

/* 粗略 token 估算：中文按 1 字≈1 token，英文/符号按 4 字节≈1 token */
static int 估token(const char *s) {
    if (!s) return 0;
    int 中文 = 0, 其它 = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int n = utf8_next(p);
        if (n >= 3) 中文++;
        else 其它++;
        p += n;
    }
    return 中文 + 其它 / 4;
}

static void 打印一项(const char *名字, const char *内容) {
    if (!内容) 内容 = "";
    printf("  %-14s %6zu 字节  ≈%5d token\n", 名字, strlen(内容), 估token(内容));
}

static void 统计(Config *c) {
    Session *s = session_new(c, (SessionCallbacks){0});
    if (!s) { printf("创建会话失败\n"); return; }

    /*
     * 先按真实运行的顺序把插件和工具包装好，否则这里的「工具定义」
     * 只算内置那 16 个，比实际请求少一截（老版本就差在这）。
     */
    tools_load_plugins(c);
    kits_scan(c);
    kits_load_default(c);

    char *sys = build_system_prompt(c, s);
    cJSON *tools = 建工具定义();
    char *tj = cJSON_PrintUnformatted(tools);
    char *hand = memory_read_handoff(c);
    char *kits = kits_index_text(c);
    char *skills = skills_read_index(c);

    printf("每轮固定开销（不含历史对话）：\n\n");
    打印一项("系统提示词", sys);
    打印一项("工具定义", tj);
    打印一项("交接文档", hand);

    /* 交接文档余量：文件越长，越该知道离上限还有多少 */
    {
        size_t 上限 = (c->handoff_max_bytes > 0) ? (size_t)c->handoff_max_bytes : 12000;
        size_t 实际 = hand ? strlen(hand) : 0;
        if (实际 <= 上限) {
            printf("  %-14s 上限 %zu 字节，用 %zu%%，余 %zu\n",
                   "", 上限, 实际 * 100 / 上限, 上限 - 实际);
        } else {
            printf("  %-14s 上限 %zu 字节，已超 %zu 字节（尾部不会进上下文）\n",
                   "", 上限, 实际 - 上限);
        }
    }
    printf("\n明细：\n");
    打印一项("  工具包索引", kits);
    打印一项("  Skill 索引", skills);

    /*
     * 只列真正拼进系统提示词的段落。
     * 压缩.md 不在里面 —— build_system_prompt() 只放一句固定提示，
     * 全文要等真压缩时才读。列出来会让人以为它每轮都花钱。
     * 末尾补一行「其它」，把固定提示句的字节补上，让明细能对上总数。
     */
    const char *段名[] = {"提示词.md", "规则.md", "工作区.txt"};
    size_t 明细和 = 0;
    if (kits) 明细和 += strlen(kits);
    if (skills) 明细和 += strlen(skills);
    for (int i = 0; i < 3; i++) {
        char *段 = config_read_text(c, 段名[i], NULL);
        char *净 = strip_html_comments(段 ? 段 : "");
        打印一项(段名[i], 净);
        明细和 += strlen(净);
        free(净);
        free(段);
    }
    {
        size_t 总 = strlen(sys ? sys : "");
        long 差 = (long)总 - (long)明细和;
        if (差 > 0) {
            /* 这里打印的是「差额本身」，不是一段文本，所以不能走 打印一项() */
            size_t n = (size_t)差;
            printf("  %-14s %6zu 字节  ≈%5d token\n", "  固定提示句", n, (int)(n / 3));
        }
    }

    /*
     * 压缩阈值：改完配置能一眼确认是否生效。
     * 分母是「有效输入预算」，不是窗口本身 —— 扣掉输出预留、
     * 再受 CONTEXT_BUDGET 压制，这才是三档百分比真正乘的那个数。
     */
    {
        int 预算 = compress_input_budget(c);
        printf("\n压缩阈值（分母 = 有效输入预算 %d token）：\n", 预算);
        printf("  提示 %d%% (%d)   清理 %d%% (%d)   归档 %d%% (%d)\n",
               (int)(c->prompt_at * 100),  (int)(预算 * c->prompt_at),
               (int)(c->clean_at * 100),   (int)(预算 * c->clean_at),
               (int)(c->archive_at * 100), (int)(预算 * c->archive_at));
        printf("  归档保留最近 %d 轮 / 清理间隔 %d 条\n",
               c->keep_turns, c->clean_interval);
    }

    printf("\n合计约 %d token（历史对话越长，之后每轮还会再加）。\n",
           估token(sys) + 估token(tj) + 估token(hand));
    printf("实际请求的 prompt_tokens 以底栏「入」为准；命中缓存的部分单价更低。\n");

    free(sys); free(hand); free(kits); free(skills); free(tj);
    cJSON_Delete(tools);
    session_free(s);
}

/* --检查 */
static int 做检查(Config *c) {
    printf("配置文件：%s\n", c->config_path);
    printf("工作区　：%s\n", c->workspace);
    printf("模型　　：%s\n", c->model);
    printf("接口　　：%s\n", c->endpoint);
    printf("思考强度：%s\n", c->reasoning);
    printf("模型窗口：%d K\n", c->context_k);
    int budget = compress_input_budget(c);
    printf("压缩预算：%d token\n", budget);
    printf("压缩阈值：清理 %.0f%% / 归档 %.0f%%\n",
           c->clean_at * 100, c->archive_at * 100);
    printf("　　　　　实际：清理 %d / 归档 %d token\n",
           (int)(budget * c->clean_at), (int)(budget * c->archive_at));
    const char *curl = find_curl(c->curl);
    printf("curl　　：%s\n", (curl && *curl) ? curl : "（找不到可用的 curl）");

    char 错误[2048];
    int 问题 = config_check(c, 错误, sizeof(错误));
    printf("\n");
    if (问题) {
        printf("有问题：\n");
        printf("%s", 错误);
        return 1;
    }
    printf("✓ 配置没问题\n");
    return 0;
}

/* main 的启动开关集中放这儿，方便把 main 拆成几个小函数。 */
typedef struct {
    int 只要检查;
    int 只要配置;
    int 要测试;
    int 要统计;
    int 要接口;
    int 要自检;
    int 要内核;
    int 要工具;
    const char *一次性文本;
    const char *配置名字;
    const char *工作区参数;
} 启动选项;

/* 从 main 拆出来的：扫一遍 argv 填进 *p。
 * 返回 1 = 已经处理完了（--版本 / --帮助），退出码写在 *退出码；返回 0 = 继续往下走。 */
static int 解析启动参数(int argc, char **argv, 启动选项 *p, int *退出码) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--检查") || !strcmp(argv[i], "-c")) {
            p->只要检查 = 1;
        } else if (!strcmp(argv[i], "--测试")) {
            p->要测试 = 1;
        } else if (!strcmp(argv[i], "--统计")) {
            p->要统计 = 1;
        } else if (!strcmp(argv[i], "--接口")) {
            p->要接口 = 1;
        } else if (!strcmp(argv[i], "--json")) {
            g_json_mode = 1;
        } else if (!strcmp(argv[i], "--自检")) {
            p->要自检 = 1;
        } else if (!strcmp(argv[i], "--内核")) {
            p->要内核 = 1;
        } else if (!strcmp(argv[i], "--工具")) {
            p->要工具 = 1;
        } else if (!strcmp(argv[i], "--一次性") || !strcmp(argv[i], "-p")) {
            /* 9.1.30：下一个参数以 - 开头就是别的开关，不吃它。
             * `mxy -p --json "问题"` 以前会把 --json 当提示词发出去。
             * 单个 "-" 算提示词（跟 cat 一样）。 */
            if (i + 1 < argc && (argv[i + 1][0] != '-' || argv[i + 1][1] == '\0'))
                p->一次性文本 = argv[++i];
        } else if (!strcmp(argv[i], "--resume")) {
            if (i + 1 < argc) snprintf(g_续接sid, sizeof(g_续接sid), "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--continue")) {
            snprintf(g_续接sid, sizeof(g_续接sid), "%s", "@最新");
        } else if (!strcmp(argv[i], "--配置")) {
            p->只要配置 = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') p->配置名字 = argv[++i];
        } else if (!strcmp(argv[i], "--工作区") || !strcmp(argv[i], "-w")) {
            if (i + 1 < argc) p->工作区参数 = argv[++i];
        } else if (!strcmp(argv[i], "--版本") || !strcmp(argv[i], "-v")) {
            printf("mxy %s\n", MXY_VERSION);
            *退出码 = 0;
            return 1;
        } else if (!strcmp(argv[i], "--帮助") || !strcmp(argv[i], "-h")) {
            打印用法();
            *退出码 = 0;
            return 1;
        } else if (argv[i][0] != '-' || argv[i][1] == '\0') {
            /* 9.1.31（F3）：既不是开关、也不是哪个开关的取值的裸词，当提示词。
             * 以前 `mxy -p --json "问题"` 里那个 "问题" 没有任何分支收：一次性文本
             * 是空的，于是静默进交互界面 —— 三个模板全写的这个顺序。 */
            if (!p->一次性文本) {
                p->一次性文本 = argv[i];
            } else {
                fprintf(stderr, "多余的参数：%s\n", argv[i]);
                *退出码 = 1;
                return 1;
            }
        }
    }
    return 0;
}

/* 从 main 拆出来的：按「--工作区」改环境变量，让路径发现走这个 */
static void 用指定工作区(const 启动选项 *p) {
    /* 指定了工作区：改环境变量，让路径发现走这个 */
    if (p->工作区参数) {
        char *cfg = path_join(p->工作区参数, "配置/config.txt");
        setenv("MXY_CONFIG", cfg, 1);
        free(cfg);
    }
}

/* 从 main 拆出来的：初始化配置 + 读配置 + 写启动记录。
 * 返回 0 = 可以继续；返回 1 = 读配置失败，原因已打印。 */
static int 载入配置(Config *cfg, int 只要配置) {
    config_init(cfg);

    char 配置路径[MAX_PATH_LEN];
    config_locate(配置路径, sizeof(配置路径));
    int loaded = config_load(cfg, 配置路径) == 0;
    if (!loaded && !只要配置) {
        fprintf(stderr, "读取配置或危险命令清单失败，请检查 %s 及其配置目录\n", 配置路径);
        config_free(cfg);
        return 1;
    }
    if (loaded) {
        {
            /* 启动记录：出现「两个实例」时，这份日志就是证据。 */
            char 日志[MAX_PATH_LEN];
            snprintf(日志, sizeof(日志), "%s/03-临时/mxy-启动.log", cfg->workspace);
            FILE *lf = fopen(日志, "a");
            if (lf) {
                char 时间[32];
                time_now_str(时间, sizeof(时间));
                fprintf(lf, "%s pid=%ld ver=%s ws=%s\n", 时间, (long)getpid(), MXY_VERSION, cfg->workspace);
                fclose(lf);
            }
        }
        memory_repair_legacy_backups(cfg);
    }
    return 0;
}

/* 从 main 拆出来的：一次性子命令（--检查/--配置/--测试/--工具/--一次性/--内核/--自检/--接口/--统计），
 * 顺便处理 MXY_HOOKS 那个开关。
 * 返回 1 = 已经办完，退出码写在 *退出码；返回 0 = 不是子命令，继续启动界面。 */
static int 跑子命令(Config *cfg, 启动选项 *p, int *退出码) {
    if (p->只要检查) {
        int rc = 做检查(cfg);
        *退出码 = rc;
        return 1;
    }
    if (p->只要配置) {
        显示配置(cfg, p->配置名字);
        *退出码 = 0;
        return 1;
    }
    if (p->要测试) {
        int rc = 测试连接(cfg);
        *退出码 = rc;
        return 1;
    }
    if (p->要工具) {
        列工具(cfg);
        *退出码 = 0;
        return 1;
    }

    /*
     * 8.5：钩子默认只在交互模式跑，防止脚本套娃；
     * 批处理确实想收通知时，显式设 MXY_HOOKS=1。
     */
    {
        const char *hooks_on = getenv("MXY_HOOKS");
        if (hooks_on && *hooks_on && config_parse_bool(hooks_on, 0)) g_hooks_enabled = 1;
    }

    if (p->一次性文本) {
        int rc = 一次性(cfg, p->一次性文本);
        *退出码 = rc;
        return 1;
    }

    if (p->要内核) {
        内核信息(cfg);
        *退出码 = 0;
        return 1;
    }

    if (p->要自检) {
        int rc = 自检(cfg);
        *退出码 = rc ? 1 : 0;
        return 1;
    }

    if (p->要接口) {
        接口(cfg);
        *退出码 = 0;
        return 1;
    }

    if (p->要统计) {
        统计(cfg);
        *退出码 = 0;
        return 1;
    }
    return 0;
}

/* 9.1.31：OOM 收尾用的会话指针 + 尽力存盘（util.c 的退出路径会调）。
 * 尽量不分配：session_save 内部要分配，失败的路径已被 g_mxy_fatal_busy 挡住。 */
static Session *g_当前会话 = NULL;
static void OOM存盘(void) {
    if (!g_当前会话) return;
    session_repair(g_当前会话);
    (void)session_save(g_当前会话);
}

/* 从 main 拆出来的：建目录树 → 配置自检 → 起界面 → 存盘收尾，返回进程退出码 */
static int 跑界面(Config *cfg) {
    建目录树(cfg->workspace);

    char 错误[2048];
    int 问题 = config_check(cfg, 错误, sizeof(错误));
    if (问题) {
        printf("启动前先解决这些问题：\n\n");
        printf("%s", 错误);
        printf("\n配置文件：%s\n", cfg->config_path);
        return 1;
    }

    /* 界面是交互式 TUI：stdin/stdout 不是终端会一直是乱码，直接说清楚 */
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        printf("mxy 是交互式界面，需要在终端里直接运行。\n");
        printf("比如：在 Termux 里敲 mxy，不要重定向输入输出。\n");
        return 1;
    }

    /* 启动界面 */
    SessionCallbacks cb;
    memset(&cb, 0, sizeof(cb));
    cb.on_text = ui_on_text;
    cb.on_content = ui_on_content;
    cb.on_thinking = ui_on_thinking;
    cb.on_thinking_done = ui_on_thinking_done;
    cb.on_tool = ui_on_tool;
    cb.on_tool_result = ui_on_tool_result;
    cb.confirm = ui_confirm;
    cb.take_interjection = ui_take_interjection;

    tools_load_plugins(cfg);      /* 插件只在这里扫一次，之后全是工作区的事 */

    Session *sess = session_new(cfg, cb);
    if (!sess) {
        printf("创建会话失败\n");
        return 1;
    }

    UI ui;
    ui_init(&ui, cfg, sess);
    /* 回调要拿到 TUI 指针，否则 AI 回复和工具行显示不出来 */
    sess->cb.ud = ui.tui;

    g_mxy_fatal_cleanup = term_restore_now;   /* 9.1.30：OOM 报错前至少把终端恢复 */
    g_当前会话 = sess;
    g_mxy_fatal_save = OOM存盘;               /* 9.1.31：恢复终端后尽力存一次会话 */
    g_llm_tick = ui_tick;   /* 请求进行中也能处理缩屏/状态刷新 */
    g_ui_key = ui_feed_key; /* 思考/执行中打字 = 插话 */
    g_ui_key_unit = ui_key_during_request;
    int rc = 1;
    if (ui_install_exit_signals() != 0) perror("安装退出信号失败");
    else rc = ui_run(&ui);
    /* 退出后的保存可能报告冲突，禁止回调已离开的备用屏。 */
    memset(&sess->cb, 0, sizeof(sess->cb));
    g_llm_tick = NULL;
    g_ui_key = NULL;
    g_ui_key_unit = NULL;
    session_repair(sess);
    if (session_save(sess) != 0) {
        fprintf(stderr, "！会话保存失败，请检查 .会话 目录权限和存储空间\n");
        rc = 1;
    }
    ui_cleanup(&ui);
    g_mxy_fatal_save = NULL;                  /* 9.1.31：正常收尾了，别再拿旧指针去存 */
    g_当前会话 = NULL;
    session_free(sess);
    return ui_exit_signal ? 128 + ui_exit_signal : rc;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);

    启动选项 参数;
    memset(&参数, 0, sizeof(参数));
    int 退出码 = 0;
    if (解析启动参数(argc, argv, &参数, &退出码)) return 退出码;

    用指定工作区(&参数);

    Config cfg;
    if (载入配置(&cfg, 参数.只要配置)) return 1;

    if (跑子命令(&cfg, &参数, &退出码)) {
        config_free(&cfg);
        return 退出码;
    }

    int rc = 跑界面(&cfg);
    config_free(&cfg);
    return rc;
}
