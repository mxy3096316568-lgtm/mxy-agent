/*
 * llm.c —— 模型接口实现
 *
 * 用 curl 子进程发请求。请求体写到临时文件，用 --data-binary @file 传，
 * 避免命令行上的转义和长度问题（subzeroclaw 也是这个思路）。
 * 本文件主要函数：
 *   llm_chat     发一轮请求、收流式增量
 *   拼请求体     把消息和工具定义拼成请求 JSON
 *   处理增量     解析 SSE 增量并回调
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "llm.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* 9.1.31：整段响应的总量上限。原来只有单行 16MiB 一道，服务端一行行慢慢
 * 喷也能把内存吃光。超了直接中止请求（llm_chat 里杀掉 curl 进程组）。 */
#define 流原始总量上限    (64u * 1024 * 1024)   /* 读到的原始 SSE 字节 */
#define 流正文总量上限    (32u * 1024 * 1024)   /* 累计 正文 + 思考 */
#define 流参数总量上限    (8u  * 1024 * 1024)   /* 累计 工具调用参数 */

volatile int g_llm_abort = 0;
volatile int g_llm_abort_reason = 0;
void (*g_llm_tick)(void) = NULL;
void (*g_ui_key)(unsigned char) = NULL;
int (*g_ui_key_unit)(void) = NULL;

/* ============================================================
 * 结果对象
 * ============================================================ */

void llm_result_init(LLMResult *r) {
    memset(r, 0, sizeof(*r));
    sb_init(&r->thinking);
    sb_init(&r->content);
}

void llm_result_free(LLMResult *r) {
    sb_free(&r->thinking);
    sb_free(&r->content);
    for (int i = 0; i < r->call_count; i++) {
        free(r->calls[i].id);
        free(r->calls[i].name);
        sb_free(&r->calls[i].arguments);
        cJSON_Delete(r->calls[i].args);
    }
    free(r->calls);
    r->calls = NULL;
    r->call_count = 0;
    r->call_cap = 0;
}

static ToolCall *找或建调用(LLMResult *r, int index) {
    for (int i = 0; i < r->call_count; i++) {
        if (r->calls[i].index == index) return &r->calls[i];
    }
    if (r->call_count >= r->call_cap) {
        int cap = r->call_cap ? r->call_cap * 2 : 4;
        ToolCall *p = realloc(r->calls, sizeof(ToolCall) * (size_t)cap);
        if (!p) return NULL;
        r->calls = p;
        r->call_cap = cap;
    }
    ToolCall *t = &r->calls[r->call_count++];
    memset(t, 0, sizeof(*t));
    t->index = index;
    sb_init(&t->arguments);
    return t;
}

/* ============================================================
 * 时间
 * ============================================================ */

static double 现在秒(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -1;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

/* ============================================================
 * 子进程
 * ============================================================ */

/*
 * 启动 curl，把它的 stdout 接到管道上。
 *
 * 用 fork 而不是 popen，是为了记住进程号：中断时可以杀掉整个进程组，
 * 不用等 curl 自己超时。子进程单独成组，杀 -pid 能连 curl 一起收掉。
 */
static FILE *启动请求(const Config *cfg, const char *curl, const char *header,
                      const char *body, int errfd, int stream, pid_t *out_pid) {
    int fds[2];
    if (pipe(fds) != 0) return NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return NULL;
    }

    if (pid == 0) {
        setpgid(0, 0);
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(127);
        close(fds[1]);
        if (errfd >= 0) {
            if (dup2(errfd, STDERR_FILENO) < 0) _exit(127);
            close(errfd);
        }
        /*
         * 两个超时都做成可配（配置/config.txt）：
         *   CONNECT_TIMEOUT  连接超时，默认 30 秒。0 = 交给系统（可能卡两分钟）
         *   REQUEST_TIMEOUT  流式请求总超时，默认 900 秒
         * 以前写死 10 秒连接超时，走代理的线路经常来不及建立连接就报错，
         * 表现就是"老是连不上"；以前完全不设，又可能卡 133 秒才失败。
         */
        char 连接超时[16] = "30", 总超时[16] = "900";
        if (cfg->connect_timeout > 0) snprintf(连接超时, sizeof(连接超时), "%d", cfg->connect_timeout);
        else snprintf(连接超时, sizeof(连接超时), "%d", 130);
        int 总 = cfg->request_timeout > 0 ? cfg->request_timeout : (stream ? 900 : 30);
        snprintf(总超时, sizeof(总超时), "%d", stream ? 总 : (总 > 30 ? 30 : 总));

        execlp(curl, curl, "--silent", "--show-error", "--no-buffer",
               "--fail-with-body",
               "--connect-timeout", 连接超时,
               "--max-time", 总超时,
               /* 假流式保护：连上了但 120 秒内几乎不来数据，也早点断 */
               "--speed-limit", "1", "--speed-time", "120",
               "--header", header, "--data-binary", body, "--url", cfg->endpoint,
               "--write-out", stream ? "\nHTTP_CODE:%{http_code}\n" : "\nHTTP %{http_code}\n",
               (char *)NULL);
        _exit(127);
    }

    setpgid(pid, pid);   /* 和子进程里那句一起，保证不抢跑 */
    close(fds[1]);

    FILE *fp = fdopen(fds[0], "r");
    if (!fp) {
        close(fds[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return NULL;
    }
    *out_pid = pid;
    return fp;
}

static void 杀掉进程组(pid_t pid) {
    if (pid <= 0) return;
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
}

/* ============================================================
 * 请求
 * ============================================================ */

/* 以私有权限建立 curl 的 @file 参数。调用方保留文件至 curl 退出。 */
static char *请求文件(const Config *cfg, const char *text) {
    char *path = temp_file_path(cfg->workspace, ".mxy-request-XXXXXX");
    if (!path) return NULL;
    int fd = mkstemp(path);
    if (fd < 0) { free(path); return NULL; }
    FILE *f = fdopen(fd, "w");
    int ok = 0;
    if (f) {
        ok = fputs(text, f) >= 0;
        if (fclose(f) != 0) ok = 0;
    } else close(fd);
    StrBuf arg;
    sb_init(&arg);
    if (ok) sb_printf(&arg, "@%s", path);
    if (!arg.data) unlink(path);
    free(path);
    return arg.data;
}

static void 释放请求文件(char *arg) {
    if (arg) { unlink(arg + 1); free(arg); }
}

static char *认证头(const Config *cfg, int stream) {
    if (strpbrk(cfg->api_key, "\r\n")) return NULL;
    StrBuf text;
    sb_init(&text);
    sb_printf(&text, "Authorization: Bearer %s\nContent-Type: application/json\nAccept: %s\n",
              cfg->api_key, stream ? "text/event-stream" : "application/json");
    char *arg = text.data ? 请求文件(cfg, text.data) : NULL;
    sb_free(&text);
    return arg;
}

static int 等待请求(pid_t pid, int *status) {
    pid_t rc;
    do { rc = waitpid(pid, status, 0); } while (rc < 0 && errno == EINTR);
    return rc == pid && WIFEXITED(*status) ? WEXITSTATUS(*status) : -1;
}

int llm_diagnose(const Config *cfg) {
    const char *curl = find_curl(cfg->curl);
    if (!curl || !*curl || !cfg->api_key[0]) {
        puts("请检查 curl 和 API_KEY 配置");
        return 1;
    }
    cJSON *req = cJSON_Parse("{\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],\"max_tokens\":8,\"stream\":false}");
    char *json = req && cJSON_AddStringToObject(req, "model", cfg->model) ? cJSON_PrintUnformatted(req) : NULL;
    cJSON_Delete(req);
    char *body = json ? 请求文件(cfg, json) : NULL;
    char *header = 认证头(cfg, 0);
    free(json);
    pid_t child = -1;
    FILE *fp = body && header ? 启动请求(cfg, curl, header, body, -1, 0, &child) : NULL;
    int ok = 0;
    if (fp) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
            if (fwrite(buf, 1, n, stdout) != n) break;
        ok = feof(fp) && !ferror(fp);
        fclose(fp);
        int status;
        int code = 等待请求(child, &status);
        if (code != 0) { fprintf(stderr, "curl 退出码 %d\n", code); ok = 0; }
    } else puts("无法启动诊断请求");
    释放请求文件(header);
    释放请求文件(body);
    return ok ? 0 : 1;
}

/* 一次请求共用一张表。local 借用调用方 JSON，直到流结束；仅历史里出现的名字没有调用资格。 */
typedef struct {
    const char *local;
    char wire[65];
    const cJSON *definition;
} ToolName;

typedef struct {
    ToolName *entries;
    size_t count;
} ToolNames;

static cJSON *function_name(const cJSON *item) {
    return cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(item, "function"), "name");
}

static int valid_wire_name(const char *name) {
    size_t n = strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-");
    return n > 0 && n <= 64 && !name[n];
}

static ToolName *local_entry(const ToolNames *names, const char *local) {
    for (size_t i = 0; i < names->count; i++)
        if (!strcmp(names->entries[i].local, local)) return &names->entries[i];
    return NULL;
}

static ToolName *wire_entry(const ToolNames *names, const char *wire) {
    for (size_t i = 0; i < names->count; i++)
        if (!strcmp(names->entries[i].wire, wire)) return &names->entries[i];
    return NULL;
}

static int collect_name(ToolNames *names, const cJSON *item, const cJSON *definition) {
    const char *local = cJSON_GetStringValue(function_name(item));
    if (!local || !*local) return 0;
    if (local_entry(names, local)) return 1;  /* 与内核的同名工具首项优先一致 */
    if (names->count >= (size_t)-1 / sizeof(ToolName)) return 0;
    ToolName *p = realloc(names->entries, (names->count + 1) * sizeof(*p));
    if (!p) return 0;
    names->entries = p;
    ToolName *entry = &p[names->count++];
    *entry = (ToolName){ .local = local, .definition = definition };
    if (valid_wire_name(local)) snprintf(entry->wire, sizeof(entry->wire), "%s", local);
    return 1;
}

/* 8.4.44：给内置工具起可读的 ASCII 别名，替代 FNV 散列名。
 * 散列名（mxy_2294eb60a9df761f）对人无意义，模型也更容易写错几位；
 * 可读名把幻觉率压下来。插件/工具包工具不在表里，仍走散列名兜底。
 * 撞车时自动退回散列名，不会串台。 */
static const char *可读别名(const char *local) {
    static const struct { const char *local, *wire; } 表[] = {
        {"读文件",     "read_file"},
        {"写文件",     "write_file"},
        {"改文件",     "edit_file"},
        {"列目录",     "list_dir"},
        {"搜内容",     "search"},
        {"执行命令",   "run_shell"},
        {"跑Python",   "run_python"},
        {"取网页",     "fetch_web"},
        {"手机",       "phone"},
        {"管理技能",   "skill"},
        {"管理工具包", "kit"},
        {"取工具",     "tool_schema"},
        {"调用工具",   "call_tool"},
        {"自动化",     "automation"},
        {"上下文管理", "context"},
        {"查天气",     "weather"},
        {"看图",       "view_image"},
        {NULL, NULL}
    };
    for (int i = 0; 表[i].local; i++)
        if (!strcmp(表[i].local, local)) return 表[i].wire;
    return NULL;
}

static int compare_local_names(const void *a, const void *b) {
    return strcmp(((const ToolName *)a)->local, ((const ToolName *)b)->local);
}

static int is_assistant(const cJSON *message) {
    const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "role"));
    return role && !strcmp(role, "assistant");
}

static int build_tool_names(ToolNames *names, cJSON *tools, cJSON *messages) {
    cJSON *tool, *message, *call;
    cJSON_ArrayForEach(tool, tools)
        if (!collect_name(names, tool, tool)) return 0;
    cJSON_ArrayForEach(message, messages) {
        if (!is_assistant(message)) continue;
        cJSON *calls = cJSON_GetObjectItemCaseSensitive(message, "tool_calls");
        cJSON_ArrayForEach(call, calls)
            if (!collect_name(names, call, NULL)) return 0;
    }
    /* 合法 ASCII 原名已全部占位。按原名排序，使散列或插件名撞车时的后缀与加载顺序无关。 */
    if (names->count > 1) qsort(names->entries, names->count, sizeof(ToolName), compare_local_names);
    for (size_t i = 0; i < names->count; i++) {
        ToolName *entry = &names->entries[i];
        if (entry->wire[0]) continue;
        const char *alias = 可读别名(entry->local);
        if (alias) {
            snprintf(entry->wire, sizeof(entry->wire), "%s", alias);
            if (wire_entry(names, entry->wire) == entry) continue;  /* 别名可用 */
            entry->wire[0] = '\0';                                  /* 撞车，退回散列 */
        }
        uint64_t hash = UINT64_C(14695981039346656037);
        for (const unsigned char *p = (const unsigned char *)entry->local; *p; p++)
            hash = (hash ^ *p) * UINT64_C(1099511628211);
        char candidate[65];
        snprintf(candidate, sizeof(candidate), "mxy_%016" PRIx64, hash);
        for (size_t suffix = 1; wire_entry(names, candidate); suffix++)
            snprintf(candidate, sizeof(candidate), "mxy_%016" PRIx64 "_%zu", hash, suffix);
        snprintf(entry->wire, sizeof(entry->wire), "%s", candidate);   /* candidate 最长 64+后缀 */
    }
    return 1;
}

static int translate_function_name(cJSON *item, const ToolNames *names) {
    cJSON *name = function_name(item);
    ToolName *entry = cJSON_IsString(name) ? local_entry(names, name->valuestring) : NULL;
    return entry && cJSON_SetValuestring(name, entry->wire);
}

static cJSON *request_tools(cJSON *tools, const ToolNames *names) {
    cJSON *array = cJSON_CreateArray(), *tool;
    if (!array) return NULL;
    cJSON_ArrayForEach(tool, tools) {
        ToolName *entry = local_entry(names, function_name(tool)->valuestring);
        if (entry->definition != tool) continue;
        cJSON *copy = cJSON_Duplicate(tool, 1);
        if (!copy || !translate_function_name(copy, names) || !cJSON_AddItemToArray(array, copy)) {
            cJSON_Delete(copy);
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}

/* 仅复制需要改写的 tool_calls，其余协议字段继续借用。 */
static cJSON *请求消息(cJSON *messages, const ToolNames *names) {
    if (!cJSON_IsArray(messages)) return cJSON_Duplicate(messages, 1);

    cJSON *array = cJSON_CreateArray();
    if (!array) return NULL;
    cJSON *message;
    cJSON_ArrayForEach(message, messages) {
        if (!cJSON_IsObject(message)) {
            if (!cJSON_AddItemReferenceToArray(array, message)) goto 失败;
            continue;
        }

        cJSON *copy = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(array, copy)) {
            cJSON_Delete(copy);
            goto 失败;
        }
        cJSON *field;
        cJSON_ArrayForEach(field, message) {
            if (strcmp(field->string, MXY_MESSAGE_TIMESTAMP) == 0) continue;
            if (names && !strcmp(field->string, "tool_calls") && is_assistant(message)) {
                cJSON *calls = cJSON_Duplicate(field, 1), *call;
                if (!cJSON_AddItemToObject(copy, field->string, calls)) {
                    cJSON_Delete(calls);
                    goto 失败;
                }
                cJSON_ArrayForEach(call, calls)
                    if (!translate_function_name(call, names)) goto 失败;
            } else if (!cJSON_AddItemReferenceToObject(copy, field->string, field)) goto 失败;
        }
    }
    return array;

失败:
    cJSON_Delete(array);
    return NULL;
}

/* 拼请求体 */
static char *拼请求体(const Config *cfg, cJSON *messages, cJSON *tools, const ToolNames *names) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "model", cfg->model);
    cJSON_AddBoolToObject(root, "stream", 1);

    cJSON *so = cJSON_CreateObject();
    cJSON_AddBoolToObject(so, "include_usage", 1);
    cJSON_AddItemToObject(root, "stream_options", so);

    /* 思考强度：不同厂商字段名不同，统一带上，服务端不认会忽略 */
    if (cfg->reasoning[0]) {
        cJSON_AddStringToObject(root, "reasoning_effort", cfg->reasoning);
    }

    /* 9.1.6：温度 / 最大输出。没配就不发，行为跟以前一样 */
    if (cfg->temperature >= 0.0) cJSON_AddNumberToObject(root, "temperature", cfg->temperature);
    if (cfg->max_tokens > 0) cJSON_AddNumberToObject(root, "max_tokens", cfg->max_tokens);

    if (messages) {
        cJSON *array = 请求消息(messages, names);
        if (!cJSON_AddItemToObject(root, "messages", array)) {
            cJSON_Delete(array);
            cJSON_Delete(root);
            return NULL;
        }
    }
    if (tools && cJSON_GetArraySize(tools) > 0) {
        cJSON *array = request_tools(tools, names);
        if (!cJSON_AddItemToObject(root, "tools", array)) {
            cJSON_Delete(array);
            cJSON_Delete(root);
            return NULL;
        }
    }

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* ============================================================
 * 解析一段增量
 * ============================================================ */

/* 9.1.21（批 4-3）：工具名是分片到达的，往 call->name 上拼（原内联版搬出来）。
 * 失败时 call->name 仍是 NULL，由调用方判。 */
static void 接工具名(ToolCall *call, const char *名) {
    if (call->name) {
        StrBuf tmp;
        sb_init(&tmp);
        sb_append(&tmp, call->name);
        sb_append(&tmp, 名);
        free(call->name);
        call->name = sb_take(&tmp);
    } else {
        call->name = str_dup(名);
    }
}

static int 处理增量(cJSON *chunk, LLMResult *r, int *finished,
                     void (*on_thinking)(const char *, void *),
                     void (*on_content)(const char *, void *),
                     void *ud,
                     double 开始时间, int *已见首字) {
    cJSON *choices = cJSON_GetObjectItem(chunk, "choices");
    if (!cJSON_IsArray(choices) || cJSON_GetArraySize(choices) > 1) return 0;

    cJSON *choice = NULL;
    cJSON_ArrayForEach(choice, choices) {
        cJSON *choice_index = cJSON_GetObjectItem(choice, "index");
        if (*finished || (choice_index && (!cJSON_IsNumber(choice_index) || choice_index->valuedouble != 0))) return 0;
        cJSON *reason = cJSON_GetObjectItem(choice, "finish_reason");
        if (reason && !cJSON_IsNull(reason)) {
            if (!cJSON_IsString(reason)) return 0;
            if (!strcmp(reason->valuestring, "stop")) *finished = 1;
            else if (!strcmp(reason->valuestring, "tool_calls")) *finished = 2;
            else if (!strcmp(reason->valuestring, "length")) {
                /* 9.1.9：给句人话，别只写 length */
                snprintf(r->error, sizeof(r->error),
                         "输出到上限被截断（最大输出 太小 或 思考太长）：调大 config.txt 的 最大输出，或把 REASONING 降一档");
                return 0;
            }
            else {
                snprintf(r->error, sizeof(r->error), "回复未完成：%.200s", reason->valuestring);
                return 0;
            }
        }
        cJSON *delta = cJSON_GetObjectItem(choice, "delta");
        if (!delta && *finished) continue;
        if (!cJSON_IsObject(delta)) return 0;

        /* 思考内容 */
        cJSON *rc = cJSON_GetObjectItem(delta, "reasoning_content");
        if (!cJSON_IsString(rc)) rc = cJSON_GetObjectItem(delta, "reasoning");
        if (cJSON_IsString(rc) && rc->valuestring && rc->valuestring[0]) {
            if (!*已见首字) {
                r->first_token_sec = 现在秒() - 开始时间;
                *已见首字 = 1;
            }
            sb_append(&r->thinking, rc->valuestring);
            if (r->thinking.len + r->content.len > 流正文总量上限) {
                snprintf(r->error, sizeof(r->error),
                         "流式正文超过总量上限 %u MiB，已中止",
                         (unsigned)(流正文总量上限 / (1024 * 1024)));
                return 0;
            }
            if (on_thinking) on_thinking(rc->valuestring, ud);
        }

        /* 正文 */
        cJSON *ct = cJSON_GetObjectItem(delta, "content");
        if (cJSON_IsString(ct) && ct->valuestring && ct->valuestring[0]) {
            if (!*已见首字) {
                r->first_token_sec = 现在秒() - 开始时间;
                *已见首字 = 1;
            }
            sb_append(&r->content, ct->valuestring);
            if (r->thinking.len + r->content.len > 流正文总量上限) {
                snprintf(r->error, sizeof(r->error),
                         "流式正文超过总量上限 %u MiB，已中止",
                         (unsigned)(流正文总量上限 / (1024 * 1024)));
                return 0;
            }
            if (on_content) on_content(ct->valuestring, ud);
        }

        /* 工具调用：分片到达 */
        cJSON *tcs = cJSON_GetObjectItem(delta, "tool_calls");
        if (tcs && !cJSON_IsNull(tcs) && !cJSON_IsArray(tcs)) return 0;
        if (cJSON_IsArray(tcs)) {
            cJSON *tc = NULL;
            cJSON_ArrayForEach(tc, tcs) {
                cJSON *idx = cJSON_GetObjectItem(tc, "index");
                if (!cJSON_IsNumber(idx) || idx->valuedouble != idx->valueint || idx->valueint < 0 || idx->valueint >= 128) return 0;
                cJSON *type = cJSON_GetObjectItem(tc, "type");
                if (type && (!cJSON_IsString(type) || strcmp(type->valuestring, "function"))) return 0;
                ToolCall *call = 找或建调用(r, idx->valueint);
                if (!call) return 0;

                cJSON *id = cJSON_GetObjectItem(tc, "id");
                if (id && !cJSON_IsNull(id) && !cJSON_IsString(id)) return 0;
                if (cJSON_IsString(id) && id->valuestring[0]) {
                    if (call->id && strcmp(call->id, id->valuestring)) return 0;
                    if (!call->id && !(call->id = str_dup(id->valuestring))) return 0;
                }

                cJSON *fn = cJSON_GetObjectItem(tc, "function");
                if (fn && !cJSON_IsObject(fn)) return 0;
                if (cJSON_IsObject(fn)) {
                    cJSON *name = cJSON_GetObjectItem(fn, "name");
                    if (name && !cJSON_IsNull(name) && !cJSON_IsString(name)) return 0;
                    if (cJSON_IsString(name) && name->valuestring && name->valuestring[0]) {
                        接工具名(call, name->valuestring);
                        if (!call->name) return 0;
                    }
                    cJSON *args = cJSON_GetObjectItem(fn, "arguments");
                    if (args && !cJSON_IsString(args)) return 0;
                    if (cJSON_IsString(args) && args->valuestring) {
                        sb_append(&call->arguments, args->valuestring);
                        if (call->arguments.len > 流参数总量上限) {
                            snprintf(r->error, sizeof(r->error),
                                     "工具调用参数超过总量上限 %u MiB，已中止",
                                     (unsigned)(流参数总量上限 / (1024 * 1024)));
                            return 0;
                        }
                    }
                }
            }
        }
    }
    return 1;
}

static int 比较调用序号(const void *lhs, const void *rhs) {
    return ((const ToolCall *)lhs)->index - ((const ToolCall *)rhs)->index;
}

/* 模型偶尔会把工具名写错几位。8.4.44 起内置工具用可读别名（read_file 之类），
 * 插件仍用 FNV 散列名；下面的纠正只对 mxy_ 开头的散列名生效，
 * 可读名写错就直接跳过那一条（不再整批作废）。
 * 历史上的报错样例：写文件 mxy_2294eb60a9df761f 写成 ...b9df761f；
 * 改文件 mxy_390e5a30013a6e44 写成 mxy_08de5a30013a6e44（编辑距离 3）；
 * 跑Python mxy_08d144887a4cb895 写成 mxy_08d144887a4cb075a9（编辑距离 4）。
 * 只要最近的候选唯一、且第二名明显更远，就当同一工具，避免整批作废白丢一轮。
 * 实测 16 个真名之间最小编辑距离 11，阈值 5 不会串台。 */
#define 近似上限距离 5

static int 编辑距离(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 64 || lb > 64) return 999;
    int prev[65], cur[65];
    for (size_t j = 0; j <= lb; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= la; i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= lb; j++) {
            int del = prev[j] + 1, ins = cur[j - 1] + 1;
            int sub = prev[j - 1] + (a[i - 1] != b[j - 1]);
            int m = del < ins ? del : ins;
            cur[j] = m < sub ? m : sub;
        }
        memcpy(prev, cur, (lb + 1) * sizeof(int));
    }
    return prev[lb];
}

static ToolName *近似wire_entry(const ToolNames *names, const char *wire) {
    if (strncmp(wire, "mxy_", 4)) return NULL;
    ToolName *hit = NULL;
    int 最近 = 999, 次近 = 999;
    for (size_t i = 0; i < names->count; i++) {
        if (!names->entries[i].definition) continue;
        int d = 编辑距离(names->entries[i].wire, wire);
        if (d < 最近) { 次近 = 最近; 最近 = d; hit = &names->entries[i]; }
        else if (d < 次近) 次近 = d;
    }
    if (!hit || 最近 > 近似上限距离) return NULL;
    /* 第二名也差不多近就不猜，宁可报错让人看清 */
    if (次近 <= 最近 + 1) return NULL;
    return hit;
}

/* 兜底：模型把两个工具名粘在一起写（实例 mxy_2294eb60b9fef11e87507562 =
 * 写文件 mxy_2294eb60a9df761f 的前半段 + 改文件 mxy_b1fef11e87507562 的后半段），
 * 长度超过 20 位。这种情况编辑距离太大，改成比「公共后缀长度」。
 * 只用后缀：前缀 mxy_ 四个字符人人相同，加上粘连的前半个名字会把无关候选顶高。
 * 实测 16 个真名两两公共后缀最多 1 位，2000 个随机垃圾名零误判。 */
#define 后缀下限 10
static int 公共后缀(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b), m = 0;
    while (m < la && m < lb && a[la - 1 - m] == b[lb - 1 - m]) m++;
    return (int)m;
}

static ToolName *粘连wire_entry(const ToolNames *names, const char *wire) {
    if (strncmp(wire, "mxy_", 4)) return NULL;
    size_t wl = strlen(wire);
    if (wl <= 20 || wl > 64) return NULL;   /* 只处理比正常名更长的粘连名 */
    ToolName *hit = NULL;
    int 最近 = 0, 次近 = 0;
    for (size_t i = 0; i < names->count; i++) {
        if (!names->entries[i].definition) continue;
        int d = 公共后缀(names->entries[i].wire, wire);
        if (d > 最近) { 次近 = 最近; 最近 = d; hit = &names->entries[i]; }
        else if (d > 次近) 次近 = d;
    }
    if (!hit || 最近 < 后缀下限) return NULL;
    /* 第二名后缀也长，说不清到底要调哪个，报错 */
    if (次近 + 4 > 最近) return NULL;
    return hit;
}

static int 解析整批(LLMResult *r, const ToolNames *names) {
    if (!r->call_count) return 1;
    qsort(r->calls, (size_t)r->call_count, sizeof(*r->calls), 比较调用序号);
    for (int i = 0; i < r->call_count; i++) {
        ToolCall *t = &r->calls[i];
        /* 8.4.49：网关过滤掉部分调用后序号可能断口（如只剩 index=1）。
           比较调用序号已排好序，只要 id 不重复就按出现顺序重编成 0..n-1。
           之前硬要求 t->index == i，碰上断口就整批判失败报「工具调用批次不完整」。 */
        t->index = i;
        if (!t->id || !*t->id || !t->name || !*t->name || !t->arguments.data) return 0;
        for (int j = 0; j < i; j++) if (!strcmp(t->id, r->calls[j].id)) return 0;
        t->args = cJSON_ParseWithOpts(t->arguments.data, NULL, 1);
        if (!cJSON_IsObject(t->args)) return 0;
        /* 等所有 SSE 分片收齐再匹配。兼容直接回传中文原名的网关。 */
        ToolName *entry = wire_entry(names, t->name);
        if (!entry) entry = local_entry(names, t->name);
        if (!entry) {
            entry = 近似wire_entry(names, t->name);
            if (entry) log_debug("工具名自动纠正：%s → %s", t->name, entry->wire);
        }
        if (!entry) {
            entry = 粘连wire_entry(names, t->name);
            if (entry) log_debug("工具名粘连纠正：%s → %s", t->name, entry->wire);
        }
        if (!entry || !entry->definition) {
            /*
             * 8.4.44：只废这一条，不再整批作废。
             *
             * 以前这里 return 0，一个幻觉出来的工具名就把同批其它合法调用
             * 一起丢掉，白烧一轮。现在打 invalid 标记，执行阶段给该条补一条
             * 说明性 tool 结果，其余照常跑。
             * 只有结构性错误（index 错位 / id 重复 / 参数不是合法 JSON）才整批作废。
             */
            t->invalid = 1;
            log_debug("工具名不在表里，跳过该条：%s", t->name);
            continue;
        }
        char *local = str_dup(entry->local);
        if (!local) return 0;
        free(t->name);
        t->name = local;
    }
    return 1;
}

/* cJSON 的 valueint 已钳在 int 范围内；拒绝溢出、小数及负值。 */
static int 读计数(const cJSON *field, int *count) {
    if (!cJSON_IsNumber(field) || field->valueint < 0 || field->valuedouble != field->valueint) return 0;
    *count = field->valueint;
    return 1;
}

static int 估算字节(size_t bytes) {
    size_t tokens = bytes / 3;
    if (tokens > INT_MAX) return INT_MAX;
    return tokens ? (int)tokens : 1;
}

/* 解析用量 */
static void 处理用量(cJSON *chunk, LLMResult *r) {
    cJSON *usage = cJSON_GetObjectItem(chunk, "usage");
    if (!cJSON_IsObject(usage)) return;

    cJSON *pt = cJSON_GetObjectItem(usage, "prompt_tokens");
    cJSON *ct = cJSON_GetObjectItem(usage, "completion_tokens");
    cJSON *det = cJSON_GetObjectItem(usage, "prompt_tokens_details");
    cJSON *cached = cJSON_GetObjectItem(det, "cached_tokens");
    r->input_tokens_known = 读计数(pt, &r->input_tokens);
    r->output_tokens_known = 读计数(ct, &r->output_tokens);
    r->cached_tokens_known = r->input_tokens_known && 读计数(cached, &r->cached_tokens)
                          && r->cached_tokens <= r->input_tokens;
    if (!r->cached_tokens_known) r->cached_tokens = 0;

    /* 思考 token：服务端没回这个字段就记 0，不猜 */
    cJSON *ctd = cJSON_GetObjectItem(usage, "completion_tokens_details");
    cJSON *rtk = cJSON_GetObjectItem(ctd, "reasoning_tokens");
    r->reasoning_tokens_known = r->output_tokens_known && 读计数(rtk, &r->reasoning_tokens)
                             && r->reasoning_tokens <= r->output_tokens;
    if (!r->reasoning_tokens_known) r->reasoning_tokens = 0;
}

/* ============================================================
 * 主流程
 * ============================================================ */

/* 读流式响应：select 里同时盯键盘和管道，按 ESC 才能真正中断 */
static void 读流循环(FILE *fp, LLMResult *out, int *done, int *finished, int *http_code,
                    StrBuf *line, StrBuf *原始, int *已见首字, int 能读键盘, double 开始,
                    void (*on_thinking)(const char *, void *), void (*on_content)(const char *, void *), void *ud) {
    size_t 已读字节 = 0;   /* 9.1.31：整段原始流的总量计数 */
    while (1) {
        if (g_llm_abort) {
            snprintf(out->error, sizeof(out->error), "已中断");
            break;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        int fd = fileno(fp);
        if (fd < 0 || fd >= FD_SETSIZE) { snprintf(out->error, sizeof(out->error), "流管道不可用"); break; }
        FD_SET(fd, &rfds);
        int maxfd = fd;
        if (能读键盘) {
            FD_SET(STDIN_FILENO, &rfds);
            if (STDIN_FILENO > maxfd) maxfd = STDIN_FILENO;
        }

        /* 200ms 超时：顺便让界面处理缩屏/刷新状态 */
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        int sel = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        int sel_errno = errno;
        if (g_llm_tick) g_llm_tick();
        if (g_llm_abort) break;
        if (sel < 0) {
            if (sel_errno == EINTR) continue;
            snprintf(out->error, sizeof(out->error), "读取流失败：%s", strerror(sel_errno));
            break;
        }
        if (sel == 0) continue;

        if (能读键盘 && FD_ISSET(STDIN_FILENO, &rfds)) {
            int 继续 = 1;
            if (g_ui_key_unit) {
                继续 = g_ui_key_unit();
            } else {
                unsigned char k = 0;
                if (read(STDIN_FILENO, &k, 1) == 1 && (k == 0x1b || k == 0x03)) 继续 = 0;
            }
            if (!继续) {
                g_llm_abort = 1;
                g_llm_abort_reason = 1;
                snprintf(out->error, sizeof(out->error), "已中断");
                break;
            }
            continue;
        }

        if (!FD_ISSET(fd, &rfds)) continue;
        char buf[8192];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n < 0 || line->len) snprintf(out->error, sizeof(out->error), "流式响应中途断开");
            break;
        }
        已读字节 += (size_t)n;
        if (已读字节 > 流原始总量上限) {
            snprintf(out->error, sizeof(out->error),
                     "流式响应超过总量上限 %u MiB，已中止",
                     (unsigned)(流原始总量上限 / (1024 * 1024)));
            break;
        }
        for (ssize_t start = 0; start < n && !g_llm_abort; ) {
            char *nl = memchr(buf + start, '\n', (size_t)(n - start));
            size_t size = nl ? (size_t)(nl - (buf + start)) : (size_t)(n - start);
            if (memchr(buf + start, '\0', size) || line->len + size > 16 * 1024 * 1024) {
                snprintf(out->error, sizeof(out->error), "流式响应行无效或超过 16 MiB");
                break;
            }
            sb_append_len(line, buf + start, size);
            start += (ssize_t)size + (nl != NULL);
            if (!nl) break;
            char *p = line->data ? str_trim_inplace(line->data) : "";
            if (str_starts(p, "HTTP_CODE:")) {
                *http_code = atoi(p + 10);
            } else if (str_starts(p, "data:")) {
                p = str_trim_inplace(p + 5);
                /* 8.4.43：[DONE] 之后服务端常补发心跳/用量行，忽略就行，不当错误 */
                if (!strcmp(p, "[DONE]")) *done = 1;
                else if (*p && !*done) {
                    cJSON *chunk = cJSON_ParseWithOpts(p, NULL, 1);
                    cJSON *err = cJSON_GetObjectItem(chunk, "error");
                    if (err && !cJSON_IsNull(err)) {
                        cJSON *msg = cJSON_GetObjectItem(err, "message");
                        snprintf(out->error, sizeof(out->error), "%s", cJSON_IsString(msg) && *msg->valuestring ? msg->valuestring : "服务端报告错误");
                    } else if (!处理增量(chunk, out, finished, on_thinking, on_content, ud, 开始, 已见首字)) {
                        if (!out->error[0]) snprintf(out->error, sizeof(out->error), "流式响应格式错误");
                    } else 处理用量(chunk, out);
                    cJSON_Delete(chunk);
                }
            } else if (*p && 原始->len < 400) {
                size_t len = strlen(p), room = 400 - 原始->len;
                sb_append_len(原始, p, len < room ? len : room);
            }
            sb_clear(line);
            if (out->error[0]) break;
        }
        if (out->error[0]) break;
}
}

int llm_chat(const Config *cfg,
             cJSON *messages,
             cJSON *tools,
             void (*on_thinking)(const char *, void *),
             void (*on_content)(const char *, void *),
             void *ud,
             LLMResult *out) {
    llm_result_init(out);
    g_llm_abort = 0;
    g_llm_abort_reason = 0;

    if (!cfg->api_key[0]) {
        snprintf(out->error, sizeof(out->error), "API_KEY 没填");
        return -1;
    }

    ToolNames names = {0};
    char *body = build_tool_names(&names, tools, messages) ? 拼请求体(cfg, messages, tools, &names) : NULL;
    if (!body) {
        free(names.entries);
        snprintf(out->error, sizeof(out->error), "拼请求体失败");
        return -1;
    }

    char *body_arg = 请求文件(cfg, body);
    char *header = 认证头(cfg, 1);
    free(body);
    char *err_path = temp_file_path(cfg->workspace, ".mxy-error-XXXXXX");
    int errfd = err_path ? mkstemp(err_path) : -1;
    const char *curl = find_curl(cfg->curl);
    pid_t child = -1;
    FILE *fp = curl && *curl && body_arg && header && errfd >= 0
             ? 启动请求(cfg, curl, header, body_arg, errfd, 1, &child) : NULL;
    if (errfd >= 0) close(errfd);
    if (!fp) {
        snprintf(out->error, sizeof(out->error), "无法准备请求文件或启动 curl");
        释放请求文件(body_arg);
        释放请求文件(header);
        if (errfd >= 0) unlink(err_path);
        free(err_path);
        free(names.entries);
        return LLM_FAILED;
    }

    double 开始 = 现在秒();
    int 已见首字 = 0;
    int done = 0, finished = 0, http_code = 0;
    StrBuf line = {0}, 原始 = {0};

    /*
     * 读流的同时盯着键盘：按 ESC / Ctrl+C 才真的能中断。
     * 以前只查 g_llm_abort，可这时候界面主循环正卡在 llm_chat 里，
     * 根本没人去读键盘，ESC 要等这次请求结束才生效。
     */
    int 能读键盘 = isatty(STDIN_FILENO);
    读流循环(fp, out, &done, &finished, &http_code, &line, &原始, &已见首字, 能读键盘, 开始,
             on_thinking, on_content, ud);

    sb_free(&line);
    if (g_llm_abort || out->error[0]) 杀掉进程组(child);
    fclose(fp);
    int status = 0;
    int code = 等待请求(child, &status);
    释放请求文件(body_arg);
    释放请求文件(header);
    if (g_llm_abort) snprintf(out->error, sizeof(out->error), "已中断");
    else if (!out->error[0]) {
        if (http_code && (http_code < 200 || http_code >= 300)) {
            out->http_code = http_code;
            snprintf(out->error, sizeof(out->error), "服务端 HTTP %d：%.300s", http_code, 原始.data ? 原始.data : "");
        }
        else if (code != 0) {
            out->curl_code = code;
            char *err = read_file_limited(err_path, 400, NULL, NULL);
            snprintf(out->error, sizeof(out->error), "curl 退出码 %d：%s", code, err ? str_trim_inplace(err) : "");
            free(err);
        } else if (!done && !finished && 原始.data &&
                   (!strncasecmp(原始.data, "<!doctype html", 14) || !strncasecmp(原始.data, "<html", 5)))
            snprintf(out->error, sizeof(out->error), "网关返回了 HTML 网页。请核对 ENDPOINT 是否为服务商提供的聊天补全接口（通常以 /v1/chat/completions 结尾）。");
        else if (!done && !finished)
            snprintf(out->error, sizeof(out->error), "流式响应缺少完成事件：%.300s", 原始.data ? 原始.data : "");
        else if ((finished == 2 && !out->call_count) || (finished == 1 && out->call_count) || !解析整批(out, &names)) {
            if (!out->error[0]) snprintf(out->error, sizeof(out->error), "工具调用批次不完整，已跳过整批");
        }
    }
    free(names.entries);
    unlink(err_path);
    free(err_path);
    sb_free(&原始);
    out->first_token_seen = 已见首字 && 开始 >= 0 && out->first_token_sec >= 0;
    out->total_sec = 现在秒() - 开始;
    if (g_llm_abort) return LLM_CANCELLED;
    if (out->error[0]) return LLM_FAILED;

    /* 服务端没给用量就粗估（1 token ≈ 3 字符） */
    if (!out->output_tokens_known) {
        const size_t max_bytes = (size_t)-1;
        size_t bytes = out->thinking.len > max_bytes - out->content.len ? max_bytes
                     : out->thinking.len + out->content.len;
        out->output_tokens = 估算字节(bytes);
    }
    if (!out->input_tokens_known) {
        cJSON *array = 请求消息(messages, NULL);
        char *msgs = array ? cJSON_PrintUnformatted(array) : NULL;
        out->input_tokens = 估算字节(msgs ? strlen(msgs) : 0);
        free(msgs);
        cJSON_Delete(array);
    }

    return 0;
}
