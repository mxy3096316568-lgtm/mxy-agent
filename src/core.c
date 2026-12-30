/*
 * core.c —— 主循环实现
 * session_send 一次对话的主流程 · execute_tool 执行单个工具
 *   工具特性表 / 只读护栏 / 建工具定义 / 会话创建销毁 / 工具失败熔断
 *   会话与上下文 → session.c；钩子与防注入 → guard.c（9.1.21 批 4-1 拆出）
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "core_internal.h"
#include "kits.h"
#include "memory.h"
#include "skills.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <fnmatch.h>

cJSON *新历史消息(const char *role) {
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "role", role);
    cJSON_AddNumberToObject(msg, MXY_MESSAGE_TIMESTAMP, time_now_epoch());
    return msg;
}

/* HOME 环境变量；没设或为空就返回 NULL（调用方一律要判空） */
const char *家目录(void) {
    const char *h = getenv("HOME");
    return (h && *h) ? h : NULL;
}

/* ============================================================
 * 生命周期
 * ============================================================ */

/* ---------------- 只读模式（8.4.44） ---------------- */
static int g_readonly = 0;
void core_set_readonly(int on) { g_readonly = on ? 1 : 0; }
int  core_readonly(void) { return g_readonly; }




static const 工具特性 g_工具特性[] = {
    /*  名字          只读 防注入  确认            派发 */
    { "读文件",       1,   1,   确认_不用问,     派发_普通 },
    { "写文件",       0,   1,   确认_按文件开关, 派发_普通 },
    { "改文件",       0,   1,   确认_按文件开关, 派发_普通 },
    { "列目录",       1,   1,   确认_不用问,     派发_普通 },
    { "搜内容",       1,   1,   确认_不用问,     派发_普通 },
    { "执行命令",     1,   1,   确认_按命令,     派发_普通 },
    { "跑Python",     0,   1,   确认_通用,       派发_普通 },
    { "取网页",       1,   0,   确认_通用,       派发_普通 },
    { "手机",         0,   0,   确认_按手机动作, 派发_普通 },
    { "管理技能",     0,   0,   确认_按技能动作, 派发_普通 },
    { "管理工具包",   0,   0,   确认_不用问,     派发_工具包管理 },
    { "取工具",       0,   0,   确认_通用,       派发_普通 },
    { "调用工具",     0,   0,   确认_通用,       派发_普通 },
    { "自动化",       0,   0,   确认_通用,       派发_普通 },
    { "上下文管理",   0,   0,   确认_通用,       派发_上下文管理 },
    { "看图",         1,   1,   确认_通用,       派发_普通 },
};

const 工具特性 *工具特性查(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < (int)(sizeof(g_工具特性) / sizeof(g_工具特性[0])); i++)
        if (!strcmp(g_工具特性[i].name, name)) return &g_工具特性[i];
    return NULL;
}

/* 只读模式下允许的工具（名字是内核本地的中文名） */
static int 只读工具(const char *n) {
    const 工具特性 *f = 工具特性查(n);
    return f && f->只读;
}

/* 内核自带工具 + 已启用工具包（MCP）的工具，并成一个数组给模型 */
/*
 * 真正的工具表 = 内置 + 插件 + （工具包工具不多时内联）。
 * 非 static：--统计 要用它算真实开销，不能自己另拼一份。
 */
cJSON *建工具定义(void) {
    cJSON *tools = tool_definitions();

    /* 只读模式：砍掉白名单外的一切，连工具包也不内联 */
    if (g_readonly) {
        cJSON *out = cJSON_CreateArray();
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, tools) {
            cJSON *fn = cJSON_GetObjectItemCaseSensitive(it, "function");
            const char *n = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(fn, "name"));
            if (只读工具(n)) cJSON_AddItemToArray(out, cJSON_Duplicate(it, 1));
        }
        cJSON_Delete(tools);
        return out;
    }

    cJSON *kit = kits_tool_definitions(NULL);
    if (!kit) return tools;

    /*
     * 工具包的工具只在数量少（≤5）时内联，多了就走索引：
     * 系统提示里已有「可用工具包」清单，模型先用「取工具」拿 schema，
     * 再用「调用工具」执行。这样几十个工具也只占几行。
     */
    int n = cJSON_GetArraySize(kit);
    if (n <= 5) {
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kit) cJSON_AddItemToArray(tools, cJSON_Duplicate(k, 1));
    }
    cJSON_Delete(kit);
    return tools;
}

Session *session_new(Config *cfg, SessionCallbacks cb) {
    Session *s = calloc(1, sizeof(Session));
    if (!s) return NULL;

    s->cfg = cfg;
    s->messages = cJSON_CreateArray();
    if (!s->messages) { free(s); return NULL; }
    s->cb = cb;
    s->当前工程[0] = '\0';
    s->已用轮数 = 0;
    s->上次归档消息数 = 0;
    s->上次清理消息数 = 0;
    清空观测状态();
    /* 原文件只增不减，开新会话时顺手清一遍（留最新的，别的会话可能还在引用） */
    清落盘原文(cfg, "03-临时/工具原文", 300);
    清落盘原文(cfg, "03-临时/回复原文", 300);
    s->上下文上限 = 预算tokens(cfg);
    s->上下文tokens = 0;

    if (memory_new_session_id(s->sid, sizeof(s->sid)) != 0) { session_free(s); return NULL; }
    snprintf(s->title, sizeof(s->title), "（新会话）");

    memory_init_handoff(cfg);
    return s;
}

void session_free(Session *s) {
    if (!s) return;
    if (s->messages) cJSON_Delete(s->messages);
    if (s->待发图片) cJSON_Delete(s->待发图片);
    free(s->折卡);
    free(s);
}

int session_reset(Session *s) {
    if (!s || (s->保存待重试 && session_save(s))) return -1;
    Session next = { .cfg = s->cfg, .cb = s->cb, .上下文上限 = 预算tokens(s->cfg) };
    next.messages = cJSON_CreateArray();
    if (!next.messages) return -1;
    if (memory_new_session_id(next.sid, sizeof(next.sid)) != 0) {
        cJSON_Delete(next.messages);
        return -1;
    }
    snprintf(next.title, sizeof(next.title), "（新会话）");
    snprintf(next.当前工程, sizeof(next.当前工程), "%s", s->当前工程);
    清空观测状态();
    cJSON_Delete(s->messages);
    /* 9.1.30：跟 session_free 一样，待发图片也要释放并置空（next 里是 NULL） */
    if (s->待发图片) cJSON_Delete(s->待发图片);
    free(s->折卡);
    *s = next;
    return 0;
}

/* ============================================================
 * 执行工具
 * ============================================================ */

/* 9.1.6：MAX_TOOL_OUTPUT 就是最终值，读文件不再单独抬到 30000。
   以前配了 MAX_TOOL_OUTPUT=8000 也不生效（读文件永远至少 30000），属于「配了不生效」。 */
static char *截断输出(Config *cfg, const char *name, char *s) {
    (void)name;
    int max = cfg->max_tool_output;
    if (max <= 0) max = 15000;
    if ((int)strlen(s) <= max) return s;

    size_t cut = utf8_safe_len(s, (size_t)max);   /* 别把汉字切成两半 */
    /* 截断标记本身也要占空间，不能只留 64 字节赌它够 */
    const char *标记 = "\n...（结果太长，已截断）";
    char *r = realloc(s, cut + strlen(标记) + 1);
    if (!r) return s;
    r[cut] = '\0';
    strcat(r, 标记);
    return r;
}

/* 9.1.14：从 execute_tool 抽出的特殊工具派发（只搬代码，逻辑与文案一字不动） */
static char *执行_管理工具包(Session *s, const char *name, cJSON *args) {
    (void)name;
        const char *action = arg_str(args, "action", "list");
        if (!strcmp(action, "list")) {
            return kits_list_text(s->cfg);
        }
        const char *n = arg_str(args, "name", "");
        char *msg = NULL;
        int ok = 0;
        if (!strcmp(action, "enable")) {
            ok = kits_enable(s->cfg, n, &msg);
        } else if (!strcmp(action, "disable")) {
            ok = kits_disable(s->cfg, n, &msg);
        } else {
            return str_dup("action 只能是 list / enable / disable");
        }
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "%s：%s",
                  ok ? (!strcmp(action,"enable") ? "已启用" : "已停用") : "失败",
                  msg ? msg : "");
        free(msg);
        return sb_take(&sb);
}

static char *执行_上下文管理(Session *s, const char *name, cJSON *args) {
    (void)name;
        const char *action = arg_str(args, "action", "status");
        StrBuf sb;
        sb_init(&sb);

        if (!strcmp(action, "status")) {
            char *st = session_context_status(s);
            sb_append(&sb, st ? st : "");
            free(st);
        } else if (!strcmp(action, "search")) {
            const char *kw = arg_str(args, "keyword", "");
            if (!*kw) return str_dup("search 需要 keyword");
            char *r = session_search_context(s, kw, 40);
            sb_append(&sb, r ? r : "");
            free(r);
        } else if (!strcmp(action, "decompress")) {
            int id = arg_int(args, "id", 0);
            char err[256] = {0};
            if (session_decompress(s, id, err, sizeof(err))) {
                sb_printf(&sb, "已恢复压缩区间 #%d 的原文（上下文会变长）", id);
            } else {
                sb_printf(&sb, "恢复失败：%s", err[0] ? err : "没找到这个编号");
            }
        } else if (!strcmp(action, "unfold")) {
            s->折到 = 0;
            s->折后输入 = 0;
            free(s->折卡);
            s->折卡 = NULL;
            存盘(s);
            sb_append(&sb, "已取消折叠，历史全部恢复原样（下一轮前缀会变，命中率掉一次）");
        } else if (!strcmp(action, "compress")) {
            int keep = arg_int(args, "keep_recent", s->cfg->keep_turns);
            const char *强调 = arg_str(args, "emphasis", "保留关键决定、文件路径、未完成事项");
            if (session_archive_with(s, 强调, keep)) {
                sb_printf(&sb, "已压缩成摘要；原文已落盘，可用 action=decompress 或 search 找回");
            } else {
                sb_append(&sb, "没有可压缩的内容（保留轮数太少，或已压过）");
            }
        } else {
            sb_append(&sb, "action 只能是 status / search / decompress / compress / unfold");
        }
        return sb_take(&sb);
}

char *execute_tool(Session *s, const char *name, cJSON *args) {
    if (g_llm_abort) return str_dup("已中断，工具未执行");
    if (!s || !tool_validate(name, args)) return str_dup("工具或参数无效，已跳过");
    cJSON empty = {0};
    empty.type = cJSON_Object;
    if (!strcmp(name, "调用工具")) {
        name = arg_str(args, "name", "");
        args = cJSON_GetObjectItemCaseSensitive(args, "args");
        if (!args) args = &empty;
    }
    /* 只读模式：白名单外一律拒绝；执行命令还要过纯只读判定 */
    if (g_readonly) {
        if (!只读工具(name))
            return str_dup("只读模式：该工具被禁用，未执行。只能读，不能写。");
        if (!strcmp(name, "执行命令") &&
            !command_is_readonly(arg_str(args, "command", "")))
            return str_dup("只读模式：这条命令含写操作，已拒绝。换个纯查看的命令。");
    }
    /* 防注入硬拒闸（9.0.5）：不看 AUTO_ALLOW，命中直接拒 */
    {
        char *拒 = 防注入闸(s, name, args);
        if (拒) {
            char *参 = args ? cJSON_PrintUnformatted(args) : NULL;
            写审计日志(name, 参, "拒绝");
            cJSON_free(参);
            return 拒;
        }
    }
    if (!只读工具(name)) {
        char *参 = args ? cJSON_PrintUnformatted(args) : NULL;
        写审计日志(name, 参, "放行");
        cJSON_free(参);
    }
    if (tool_needs_confirm(s, name, args)) {
        if (!s->cb.confirm) return str_dup("缺少用户确认，已跳过");
        char *detail = cJSON_PrintUnformatted(args);
        if (!detail) return str_dup("无法显示确认详情，已跳过");
        int decision = s->cb.confirm(name, detail, s->cb.ud);
        free(detail);
        if (decision != 1 || g_llm_abort) {
            if (g_llm_abort) return str_dup("已中断，工具未执行");
            if (decision == -1) return str_dup("确认超时，已跳过");
            if (decision == 0) return str_dup("用户拒绝了这个操作");
            return str_dup("未取得用户确认，已跳过");
        }
    }


    /* 9.1.14：按工具特性表的「派发」类别走特殊工具，其余落到底下的查表执行 */
    const 工具特性 *特 = 工具特性查(name);
    switch (特 ? 特->派发 : 派发_普通) {
    case 派发_工具包管理: return 执行_管理工具包(s, name, args);
    case 派发_上下文管理: return 执行_上下文管理(s, name, args);
    default: break;
    }

    /* 目标按与参数验证相同的顺序解析，避免同名工具更换执行身份。 */
    const Tool *t = tool_find(name);
    if (!t) {
        if (kits_has_tool(s->cfg, name)) return kits_run_tool(s->cfg, name, args);
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "没有叫「%s」的工具", name);
        return sb_take(&sb);
    }

    char *r = tool_run_selected(t, s->cfg, args, s);
    if (!r) return str_dup("工具没有返回内容");
    return r;
}

/* 9.1.10：连续只读护栏的阈值改从配置取（只读报警/只读中止，见 config.c） */

/* 命令里有没有“动笔”：重定向写文件、就地改、搬移删除都要认出来。
   >/dev/null 和 2>&1 这种只是接管道，不算。 */
static int 命令有写动作(const char *cmd) {
    if (!cmd || !*cmd) return 0;
    static const char *写[] = {
        "sed -i", "perl -i", "tee ", "mv ", "cp ", "rm ", "mkdir ", "touch ",
        "chmod ", "chown ", "truncate ", "dd ", "patch ", "pkg install",
        "pip install", "apt install", "ln -s", ">>", NULL
    };
    for (int i = 0; 写[i]; i++)
        if (strstr(cmd, 写[i])) return 1;
    for (const char *p = cmd; (p = strchr(p, '>')) != NULL; p++) {
        const char *q = p + 1;
        while (*q == '>') q++;
        if (*q == '&') continue;                       /* 2>&1 / >&2：fd 复用 */
        while (*q == ' ' || *q == '\t') q++;
        if (*q == '\0' || *q == '\n') continue;
        if (!strncmp(q, "/dev/null", 9)) continue;     /* 丢弃输出 */
        return 1;
    }
    return 0;
}

/* Python 里有没有真的写文件。open() 要带写模式才算，只读 open() 不算。 */
static int 代码有写动作(const char *code) {
    if (!code || !*code) return 0;
    static const char *写[] = {
        "write_text", "write_bytes", ".write(", "shutil.", "os.remove",
        "os.rename", "os.makedirs", "os.unlink", "os.rmdir", "os.replace",
        "os.truncate", "f.write", "dump(", NULL
    };
    for (int i = 0; 写[i]; i++)
        if (strstr(code, 写[i])) return 1;
    const char *o = code;
    while ((o = strstr(o, "open(")) != NULL) {
        const char *e = strchr(o, ')');
        const char *止 = e ? e : o + strlen(o);
        for (const char *p = o; p < 止; p++)
            if ((*p == '\'' || *p == '"') &&
                (p[1] == 'w' || p[1] == 'a' || p[1] == 'x')) return 1;
        o += 5;
    }
    return 0;
}

/* 这一批里有没有“动笔”：写文件/改文件/管理技能/管理工具包/自动化(非 list)，
   以及 执行命令、跑Python 里真的写了东西的情况（那两种最常被用来改代码）。 */
static int 是写类工具(const char *name, cJSON *args) {
    if (!name) return 0;
    if (!strcmp(name, "写文件") || !strcmp(name, "改文件")) return 1;
    if (!strcmp(name, "管理技能") || !strcmp(name, "管理工具包") || !strcmp(name, "自动化")) {
        const char *a = arg_str(args, "action", "");
        return strcmp(a, "list") != 0;
    }
    if (!strcmp(name, "执行命令")) return 命令有写动作(arg_str(args, "command", ""));
    if (!strcmp(name, "跑Python")) return 代码有写动作(arg_str(args, "code", ""));
    return 0;
}

/*
 * 9.1.19（批5-5）：工具失败熔断。
 *
 * 同一个工具连续失败 熔断阈值 次（中间成功一次就清零），这一轮就不再执行它，
 * 改给模型一句「换个说法」的提示，逼它换办法或者先问人。
 *
 * 怎么算「失败」—— 不看工具自己怎么措辞，按可信度分三档打分：
 *   1) 硬信号（一票定案）
 *      · 执行命令/跑Python：结果以「[退出码 N]」开头且 N != 0；
 *        「[超时 …]」「[被信号 …]」「[已中断]」开头
 *      · 结果以「错误：」「失败：」开头
 *   2) 结构性信号（一票定案）
 *      · 结果全文 ≤ 300 字节（错误说明都短，长输出是正经内容，不参与打词）
 *        且开头 120 字节里出现拒绝/无效/缺参一类词
 *   3) 反证（命中就不算失败）
 *      · 出现「已修改」「已写入」「已保存」「已创建」「✓」这类成功回执
 * 认不出来就当没失败 —— 宁可漏一次，也不要冤枉一个干活的工具。
 */
#define 熔断阈值 3
#define 熔断表长 8

static int 结果像失败(const char *result) {
    if (!result || !*result) return 0;

    /* 1) 硬信号 */
    if (str_starts(result, "[退出码 ")) return !str_starts(result, "[退出码 0]");
    if (str_starts(result, "[超时") || str_starts(result, "[被信号")) return 1;
    if (str_starts(result, "[已中断]")) return 1;
    if (str_starts(result, "错误：") || str_starts(result, "失败：")) return 1;

    /* 3) 反证：已经干成了就别当失败 */
    static const char *成功词[] = {
        "已修改", "已写入", "已保存", "已创建", "已删除", "已复制", "已上传",
        "已发送", "已新建", "退出码 0", "✓", NULL
    };
    for (int i = 0; 成功词[i]; i++)
        if (strstr(result, 成功词[i])) return 0;

    /* 2) 结构化措辞：只在小结果里认词，长正文不参与 */
    if (strlen(result) > 300) return 0;
    static const char *失败词[] = {
        "失败", "找不到", "不存在", "参数无效", "没有这个工具", "读不了",
        "没找到要替换的原文", "需要给", "需要提供", "缺少", "无法", "不能为空",
        "为空", "已跳过", "不在本次可用", "拒绝", "超时", "不允许", "无效", NULL
    };
    for (int i = 0; 失败词[i]; i++)
        if (strstr(result, 失败词[i])) return 1;
    return 0;
}

/* 记一次结果：失败累加，成功清零。返回累加后的次数。 */
static int 记工具结果(工具失败闸 *闸, const char *name, int 是失败) {
    if (!闸 || !name || !*name) return 0;
    int 位 = -1, 空位 = -1;
    for (int i = 0; i < 熔断表长; i++) {
        if (闸[i].名[0] && !strcmp(闸[i].名, name)) { 位 = i; break; }
        if (!闸[i].名[0] && 空位 < 0) 空位 = i;
    }
    if (位 < 0) {
        if (!是失败) return 0;              /* 没记录又没失败，不用占位 */
        if (空位 < 0) {                     /* 表满了：挤掉次数最少的 */
            空位 = 0;
            for (int i = 1; i < 熔断表长; i++)
                if (闸[i].次数 < 闸[空位].次数) 空位 = i;
        }
        位 = 空位;
        snprintf(闸[位].名, sizeof(闸[位].名), "%s", name);
        闸[位].次数 = 0;
    }
    闸[位].次数 = 是失败 ? 闸[位].次数 + 1 : 0;
    return 闸[位].次数;
}

/* 这个工具是不是已经被熔断了（连着失败够数了） */
static int 已熔断(工具失败闸 *闸, const char *name) {
    if (!闸 || !name) return 0;
    for (int i = 0; i < 熔断表长; i++)
        if (闸[i].名[0] && !strcmp(闸[i].名, name)) return 闸[i].次数 >= 熔断阈值;
    return 0;
}

/* 9.1.10：给工具返回正文算一个 FNV-1a 64 位指纹（只看前 8KB），用来判断「有没有新信息」 */
#define 指纹表长 32
static int 算指纹(const char *s, uint64_t *out) {
    if (!s || !*s) return 0;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < 8192 && s[i]; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    *out = h;
    return 1;
}

/* 逐条执行本轮模型返回的工具调用；返回 1 = 出错（本轮要中止），0 = 正常 */
static int 执行一批工具(Session *s, LLMResult *r, char *上次签名, size_t 签名长,
                        int *重复次数, int *连续只读,
                        uint64_t *见过, int *见过数, 工具失败闸 *闸) {
    int 出错 = 0;
    int 本批有写 = 0;
    int 本批有新信息 = 0;

    /* 逐个执行 */
    for (int i = 0; i < r->call_count; i++) {
        if (g_llm_tick) g_llm_tick();
        if (是写类工具(r->calls[i].name, r->calls[i].args)) 本批有写 = 1;
        if (g_llm_abort) {
            for (int k = i; k < r->call_count; k++) {
                cJSON *tm = 新历史消息("tool");
                cJSON_AddStringToObject(tm, "tool_call_id", r->calls[k].id);
                cJSON_AddStringToObject(tm, "content", "已中断，此调用未执行");
                cJSON_AddItemToArray(s->messages, tm);
            }
            出错 = 1;
            break;
        }
        /*
         * 8.4.44：工具名不在本次表里（模型幻觉/旧缓存表）。
         * 只跳过这一条，给个说明性结果，同批其它调用照常执行。
         */
        if (r->calls[i].invalid) {
            cJSON *tm = 新历史消息("tool");
            cJSON_AddStringToObject(tm, "tool_call_id",
                                    r->calls[i].id ? r->calls[i].id : "call_0");
            char 说明[512];
            snprintf(说明, sizeof(说明),
                     "这个工具名（%.80s）不在本次可用的工具表里，该调用被跳过；"
                     "同批其它调用已照常执行。请从可用工具里选一个，不要编造工具名。",
                     r->calls[i].name ? r->calls[i].name : "");
            cJSON_AddStringToObject(tm, "content", 说明);
            cJSON_AddItemToArray(s->messages, tm);
            char 提示[256];
            snprintf(提示, sizeof(提示), "工具「%.80s」不存在，已跳过该调用",
                     r->calls[i].name ? r->calls[i].name : "");
            通知(s, "系统", 提示);
            continue;
        }

        const char *name = r->calls[i].name;
        /*
         * 8.4.40 兜底：上一轮参数被落盘成 {"_原文":…,"_开头":…,"_省略":…}，
         * 模型会把占位形状当真实参数照抄，这里读回原文再校验。
         */
        还原占位(s, &r->calls[i]);
        const char *argstr = r->calls[i].arguments.data ? r->calls[i].arguments.data : "{}";

        if (!tool_validate(name, r->calls[i].args)) {
            cJSON *tm = 新历史消息("tool");
            cJSON_AddStringToObject(tm, "tool_call_id",
                                    r->calls[i].id ? r->calls[i].id : "call_0");
            {
                const char *占 = 像占位参数(argstr) ? "1" : "0";
                char 说明[512];
                if (!strcmp(占, "1"))
                    snprintf(说明, sizeof(说明),
                             "参数无效，已跳过该调用。你这次发的参数是超长参数的占位"
                             "（{\"_落盘省略\":…}），不是真的参数。请重新完整发送一次参数，"
                             "不要照抄占位，也不要用「读文件」去读它——直接重发即可。");
                else
                    snprintf(说明, sizeof(说明),
                             "参数无效，已跳过该调用（工具「%.80s」的必填字段或类型不符合要求）。"
                             "请核对后重新发送。", name);
                cJSON_AddStringToObject(tm, "content", 说明);
            }
            cJSON_AddItemToArray(s->messages, tm);
            char 提示[256];
            snprintf(提示, sizeof(提示), "工具「%.80s」参数无效，已跳过该调用", name);
            通知(s, "系统", 提示);
            continue;
        }

        /* 防死循环：同样参数连续 3 次就中止 */
        char 签名[1024];
        snprintf(签名, sizeof(签名), "%s|%s", name, argstr);
        if (!strcmp(签名, 上次签名)) {
            (*重复次数)++;
            if (*重复次数 >= 3) {
                通知(s, "系统", "检测到同一个工具反复用相同参数调用，已中止。换个思路试试。");
                /*
                 * 关键：这条 assistant 消息里可能有多个 tool_calls，
                 * 如果直接跳出，后面的调用就没有对应的 tool 结果，
                 * 历史就坏了 —— 服务端会一直回 400（interrupts a tool batch）。
                 * 所以剩下的调用一律补一条“未执行”的结果。
                 */
                for (int k = i; k < r->call_count; k++) {
                    cJSON *tm = 新历史消息("tool");
                    cJSON_AddStringToObject(tm, "tool_call_id",
                                            r->calls[k].id ? r->calls[k].id : "call_0");
                    cJSON_AddStringToObject(tm, "content", "（因防重复中止，此调用未执行）");
                    cJSON_AddItemToArray(s->messages, tm);
                }
                存盘(s);
                llm_result_free(r);
                return 1;
            }
        } else {
            snprintf(上次签名, 签名长, "%s", 签名);
            *重复次数 = 0;
        }

        /* 9.1.19（批5-5）：这个工具本轮已经连错够数 → 不再执行，换一句话劝它换办法 */
        if (已熔断(闸, name)) {
            cJSON *tm = 新历史消息("tool");
            cJSON_AddStringToObject(tm, "tool_call_id",
                                    r->calls[i].id ? r->calls[i].id : "call_0");
            char 劝[512];
            snprintf(劝, sizeof(劝),
                     "「%.60s」这个工具本轮已经连着失败 %d 次，我这边不再执行它了。"
                     "先回头看清前面那几条报错的原因，换个办法（改参数、换工具、"
                     "先读文件确认路径），或者直接跟我说卡在哪，问我该怎么走。",
                     name, 熔断阈值);
            cJSON_AddStringToObject(tm, "content", 劝);
            cJSON_AddItemToArray(s->messages, tm);
            continue;
        }

        /* 摘要给界面看 */
        if (s->cb.on_tool) {
            char 摘要[256] = {0};
            cJSON *args = r->calls[i].args;
            if (args) {
                const char *v = arg_str(args, "path", NULL);
                if (!v) v = arg_str(args, "command", NULL);
                if (!v) v = arg_str(args, "url", NULL);
                if (!v) v = arg_str(args, "名字", NULL);
                if (v) snprintf(摘要, sizeof(摘要), "%s", v);
            }
            s->cb.on_tool(name, 摘要, s->cb.ud);
        }

        /* 工具前后钩子：审计 / 限流 / 记录用 */
        {
            char *参 = r->calls[i].args ? cJSON_PrintUnformatted(r->calls[i].args) : NULL;
            hooks_run("tool_before", s, NULL, NULL, name, 参);
            cJSON_free(参);
        }

        char *result = execute_tool(s, name, r->calls[i].args);

        /* 9.1.19：连着失败就往上加，成功一次清零（结果是不是失败 见 结果像失败） */
        记工具结果(闸, name, 结果像失败(result));

        /* 9.1.10：工具返回正文没见过的内容 → 算拿到新信息（同一份文件再看一遍不算） */
        if (result && 见过 && 见过数) {
            uint64_t fp = 0;
            if (算指纹(result, &fp)) {
                int 有 = 0;
                for (int k = 0; k < 指纹表长; k++) if (见过[k] == fp) { 有 = 1; break; }
                if (!有) {
                    见过[*见过数 % 指纹表长] = fp;   /* 满了环形覆盖最旧的 */
                    (*见过数)++;
                    本批有新信息 = 1;
                }
            }
        }

        if (g_llm_abort) 出错 = 1;
        hooks_run("tool_after", s, NULL, NULL, name, NULL);

        /* 数据视图拿完整原文；模型只拿按 MAX_TOOL_OUTPUT 截过的版本 */
        if (result && s->cb.on_tool_result)
            s->cb.on_tool_result(name, result, s->cb.ud);
        if (result) result = 落盘大输出(s, name, result);
        if (result) result = 截断输出(s->cfg, name, result);

        /* 加 tool 消息 */
        cJSON *tm = 新历史消息("tool");
        cJSON_AddStringToObject(tm, "tool_call_id",
                                r->calls[i].id ? r->calls[i].id : "call_0");
        cJSON_AddStringToObject(tm, "content", result ? result : "（无结果）");
        cJSON_AddItemToArray(s->messages, tm);

        free(result);
    }

    挂工具图片(s);

    /* 9.1.10：这一批既没动手又没拿到新信息 → 计数 +1；动了笔、或拿到以前没见过的东西 → 清零 */
    if (连续只读) {
        if (本批有写 || 本批有新信息) *连续只读 = 0;
        else (*连续只读)++;
    }

    /* 整批结果齐了再落盘：文件里永远不会有“半批” */
    if (存盘(s)) 出错 = 1;
    llm_result_free(r);
    return 出错;
}

/* 回合结束钩子：通知脚本挂这里，不再依赖 AI 记不记得去跑。取最后一条助手正文作为 MXY_REPLY。 */
static void 回合结束钩子(Session *s, int 出错, const char *最近错误, int 最近curl码, int 最近http码) {
        char *末次回复 = NULL;
        for (int i = cJSON_GetArraySize(s->messages) - 1; i >= 0; i--) {
            cJSON *m = cJSON_GetArrayItem(s->messages, i);
            cJSON *r2 = cJSON_GetObjectItem(m, "role");
            if (!cJSON_IsString(r2) || strcmp(r2->valuestring, "assistant")) continue;
            cJSON *c2 = cJSON_GetObjectItem(m, "content");
            if (cJSON_IsString(c2) && c2->valuestring && *c2->valuestring) {
                末次回复 = c2->valuestring;
                break;
            }
        }
        if (出错) {
            const char *原因;
            if (g_llm_abort) 原因 = "已中断";
            else if (最近错误[0]) 原因 = 最近错误;
            else 原因 = "(内核未提供原因)";

            const char *种类 = 错误种类(最近错误, 最近curl码, 最近http码, g_llm_abort);
            /* 结构化字段：钩子直接判断，不用解析中文 */
            setenv("MXY_ERROR_KIND", 种类, 1);
            char 码[16];
            snprintf(码, sizeof(码), "%d", 最近curl码);
            setenv("MXY_CURL_CODE", 最近curl码 ? 码 : "", 1);
            snprintf(码, sizeof(码), "%d", 最近http码);
            setenv("MXY_HTTP_CODE", 最近http码 ? 码 : "", 1);

            hooks_run("turn_error", s, NULL, 原因, NULL, NULL);

            unsetenv("MXY_ERROR_KIND");
            unsetenv("MXY_CURL_CODE");
            unsetenv("MXY_HTTP_CODE");
        }
        else       hooks_run("turn_end", s, 末次回复, NULL, NULL, NULL);
}

/* 拼一轮请求：system 提示 + 历史消息渲染。失败时自己通知，返回 NULL。
 * 从 session_send 拆出来的，逻辑一字未改。 */
static cJSON *拼本轮请求(Session *s) {
    cJSON *req = cJSON_CreateArray();
    char *sysprompt = build_system_prompt(s->cfg, s);
    cJSON *sys = cJSON_CreateObject();
    int ready = req && sys && sysprompt && cJSON_AddStringToObject(sys, "role", "system") &&
                cJSON_AddStringToObject(sys, "content", sysprompt) && cJSON_AddItemToArray(req, sys);
    if (!ready) cJSON_Delete(sys);
    free(sysprompt);

    /* 图片已在每轮结束时折成带路径的占位（见 折叠全部图），历史里不再有 base64，
     * 拼请求时把消息原样引用过去即可。 */
    if (ready) ready = compress_render_messages(s, req);
    if (!ready) {
        cJSON_Delete(req);
        通知(s, "系统", "无法构造完整请求，已停止发送");
        return NULL;
    }
    return req;
}

/* 记这一轮的 assistant 消息（正文 + 全部 tool_calls）进历史。
 * 从 session_send 拆出来的，逻辑一字未改。 */
static void 记工具调用消息(Session *s, const LLMResult *r) {
    cJSON *am = 新历史消息("assistant");
    if (r->content.len > 0) {
        char *落 = 落盘回复(s, r->content.data);
        cJSON_AddStringToObject(am, "content", 落 ? 落 : r->content.data);
        free(落);
    } else {
        cJSON_AddNullToObject(am, "content");
    }

    cJSON *tcs = cJSON_CreateArray();
    for (int i = 0; i < r->call_count; i++) {
        cJSON *tc = cJSON_CreateObject();
        cJSON_AddStringToObject(tc, "id", r->calls[i].id);
        cJSON_AddStringToObject(tc, "type", "function");

        cJSON *fn = cJSON_CreateObject();
        cJSON_AddStringToObject(fn, "name",
                                r->calls[i].name ? r->calls[i].name : "");
        /*
         * 参数落盘（8.4.35）：这段代码执行完就没用了，
         * 超长的不该每轮重发。落盘失败时保持原样，不影响执行。
         */
        const char *原参 = r->calls[i].arguments.data ? r->calls[i].arguments.data : "{}";
        char *参 = 落盘参数(s, 原参);
        cJSON_AddStringToObject(fn, "arguments", 参 ? 参 : 原参);
        free(参);
        cJSON_AddItemToObject(tc, "function", fn);

        cJSON_AddItemToArray(tcs, tc);
    }
    cJSON_AddItemToObject(am, "tool_calls", tcs);
    cJSON_AddItemToArray(s->messages, am);
    /*
     * 这里故意不存盘：此刻“调用已写、结果未写”，
     * 一旦被杀就留下悬空 tool_call，整个会话会一直 400。
     * 等整批结果都补齐后再落盘（见循环末尾）。
     */
}

/* 连续只读护栏：到报警线给模型塞一句催促，到中止线通知并叫停。
 * 返回 1 = 中止。从 session_send 拆出来的，逻辑一字未改。 */
static int 只读护栏(Session *s, int 连续只读, int 只读报警阈, int 只读中止阈) {
    if (只读报警阈 > 0 && 连续只读 == 只读报警阈) {
        /* 只给模型看，不弹给用户：催它别再只看、直接动手 */
        cJSON *um = 新历史消息("user");
        char 催[256];
        snprintf(催, sizeof(催),
                 "已连续只读 %d 轮，没有任何改动。别再看，直接动手改，或者一句话说明卡在哪。",
                 只读报警阈);
        cJSON_AddStringToObject(um, "content", 催);
        cJSON_AddItemToArray(s->messages, um);
    } else if (只读中止阈 > 0 && 连续只读 >= 只读中止阈) {
        char 停[128];
        snprintf(停, sizeof(停), "已连续只读 %d 轮没动手，先停下来", 只读中止阈);
        通知(s, "系统", 停);
        return 1;
    }
    return 0;
}

/* 回合收尾：修历史、生成标题、剩余插话、折叠图、落盘、轮次上限提示。
 * 返回更新后的 出错。从 session_send 拆出来的，逻辑一字未改。 */
static int 回合收尾(Session *s, int 完成, int 出错, cJSON *tools) {
    /* 收尾对账：任何提前退出（中断/上限/防重复）都可能留下悬空调用 */
    if (修历史(s)) {
        if (s->cb.on_text)
            s->cb.on_text("系统", "已修复历史里未完成的工具调用记录", s->cb.ud);

    }

    if (完成 && s->cfg->auto_title && !s->标题已生成 && s->已用轮数 >= 1) {
        生成标题(s);
    }

    /* 轮数用完还排着的插话，至少记进历史，别悄悄丢 */
    {
        int 忽略 = 0;
        if (合并插话(s, &忽略) > 0)
            通知(s, "系统", "插话已记下，但轮次用完了，没来得及回");
    }
    /* 图只在收到它的这一轮真发给模型；一轮结束就永久折成带路径的文字占位，
     * 会话文件里不再留 base64，以后靠路径用「看图」重开。 */
    折叠全部图(s->messages);
    cJSON_Delete(tools);
    if (存盘(s)) 出错 = 1;
    if (!完成 && !出错) {
        {
            char 提示[256];
            snprintf(提示, sizeof(提示),
                     "达到模型请求轮次上限（MAX_TURNS=%d），任务尚未完成",
                     s->cfg->max_turns);
            通知(s, "系统", 提示);
        }
        出错 = 1;
    }
    return 出错;
}

/* 9.1.21（批 4-3）：用户打断那一轮的收尾整块提出来，session_send 少一层嵌套。
 * 逻辑与原内联版一字不差。 */
static void 收中断轮(Session *s, const LLMResult *r) {
    通知(s, "系统", "已中断");
    /* 把这一轮固化进历史：否则模型永远不知道被打断过。 */
    StrBuf cut;
    sb_init(&cut);
    if (r->content.len > 0) { sb_append(&cut, r->content.data); sb_append(&cut, "\n\n"); }
    sb_append(&cut, "[本轮被用户中断，未完成]");
    cJSON *am = 新历史消息("assistant");
    if (cut.data) cJSON_AddStringToObject(am, "content", cut.data);
    sb_free(&cut);
    if (am) cJSON_AddItemToArray(s->messages, am);
    修历史(s);          /* 悬空 tool_call 必须补齐，否则后面一直 400 */
    存盘(s);
}

int session_send(Session *s, const char *input) {
    if (!input || !*input) return -1;

    /* 记录本轮真实错误原文，钩子和状态文件要用它，别只传"出错"两个字 */
    char 最近错误[512];
    最近错误[0] = '\0';
    int  最近curl码 = 0, 最近http码 = 0;

    if (开场准备(s, input) < 0) return -1;

    if (!strcmp(s->title, "（新会话）")) {
        char *t = memory_guess_title(s->messages);
        snprintf(s->title, sizeof(s->title), "%s", t ? t : "");
        free(t);
    }

    cJSON *tools = 建工具定义();

    char 上次签名[1024] = {0};
    int 重复次数 = 0;
    int 完成 = 0;
    int 出错 = 0;
    int 连续只读 = 0;         /* 9.1.10：连续「没动手也没新信息」的轮数（护栏） */
    uint64_t 见过[指纹表长] = {0};   /* 9.1.10：本回合见过的工具输出指纹 */
    int 见过数 = 0;
    工具失败闸 熔断闸[熔断表长] = {{0}};   /* 9.1.19：本回合各工具连错计数 */
    int 只读报警阈 = s->cfg->只读报警;
    int 只读中止阈 = s->cfg->只读中止;
    /* 9.1.11：只读报警 = 0 是总开关 —— 报警关了就连中止一起关，整道护栏不看 */
    if (只读报警阈 <= 0) 只读中止阈 = 0;
    int 补一轮 = 0;           /* 9.1.9：轮数用完但还有插话没回 → 多给 1 轮 */

    for (int turn = 0; turn < s->cfg->max_turns + 补一轮 && !完成 && !出错; turn++) {
        /* 上一轮工具跑完/回复结束时排进来的插话，合并成一条再问模型 */
        int 本轮插话 = 合并插话(s, &出错);
        if (出错) break;
        /* 9.1.9：最后一轮里刚插进来的话，多给 1 轮专门回它（用过就作废，绝不续） */
        if (本轮插话 > 0 && turn + 1 >= s->cfg->max_turns) 补一轮 = 1;
        if (turn >= s->cfg->max_turns) 补一轮 = 0;

        /* 压缩检查 */
        if (session_compress_auto(s)) hooks_run("compress", s, NULL, NULL, NULL, NULL);

        /* 拼请求 */
        cJSON *req = 拼本轮请求(s);
        if (!req) {
            出错 = 1;
            break;
        }

        LLMResult r;
        写压缩观测(s);
        int rc = llm_chat(s->cfg, req, tools, 转发思考, 转发正文, s, &r);
        cJSON_Delete(req);
        写用量日志(s, &r);
        g_obs_上次输入 = r.input_tokens;
        g_obs_上次缓存 = r.cached_tokens_known ? r.cached_tokens : 0;
        compress_calibrate(compress_estimate_tokens(s->messages, s->折到, s->折卡), r.input_tokens);

        if (rc != 0) {
            if (rc == LLM_CANCELLED) {
                收中断轮(s, &r);
                llm_result_free(&r);
                出错 = 1;
                break;
            }
            /* 先留原文：turn_error 钩子要拿到真实原因，不能只传"出错" */
            if (r.error[0]) snprintf(最近错误, sizeof(最近错误), "%s", r.error);
            最近curl码 = r.curl_code;
            最近http码 = r.http_code;

            /*
             * 不做自动重试：断了就断在这里，把原因用中文说清楚，让用户自己决定重发。
             * （以前靠 CURL 指向的包装脚本自动重试一次，用户会觉得“老是出错又自己重来”。）
             */
            if (s->cb.on_text && r.error[0]) {
                char 人话[512], buf[1000];
                错误说人话(r.error, 人话, sizeof(人话));
                snprintf(buf, sizeof(buf), "出错：%s\n【原始信息】%s", 人话, r.error);
                s->cb.on_text("系统", buf, s->cb.ud);
            }
            llm_result_free(&r);
            出错 = 1;
            break;
        }

        /* 记用量 */
        s->输入 = r.input_tokens;
        s->输出 = r.output_tokens;
        s->有请求用量 = 1;
        s->上下文tokens = (long long)r.input_tokens + r.output_tokens;
        s->缓存 = r.cached_tokens;
        s->缓存用量已知 = r.cached_tokens_known;
        s->有首字 = r.first_token_seen;
        s->首字 = r.first_token_sec;
        s->耗时 = r.total_sec;
        double 生成秒 = r.total_sec - r.first_token_sec;
        s->速度 = (s->有首字 && 生成秒 > 0) ? r.output_tokens / 生成秒 : -1;

        /* 没有工具调用 → 本轮结束 */
        if (r.call_count == 0) {
            if (r.content.len > 0) {
                char *落 = 落盘回复(s, r.content.data);
                cJSON *am = 新历史消息("assistant");
                cJSON_AddStringToObject(am, "content", 落 ? 落 : r.content.data);
                cJSON_AddItemToArray(s->messages, am);
                free(落);
                if (存盘(s)) 出错 = 1;
                通知(s, "AI", r.content.data);
            }
            llm_result_free(&r);

            /* 回复完了，但用户中途插了话：合并成一条，接着问一轮 */
            int 有插 = 0;
            int 插条数 = 合并插话(s, &有插);
            if (插条数 > 0 || 有插) continue;
            完成 = !出错;
            break;
        }

        /* 逐项判定：合法的照常执行，不合法的补占位结果并点名，不做整批作废。 */

        /* 有工具调用：先记 assistant 消息 */
        记工具调用消息(s, &r);
        /*
         * 这里故意不存盘：此刻“调用已写、结果未写”，
         * 一旦被杀就留下悬空 tool_call，整个会话会一直 400。
         * 等整批结果都补齐后再落盘（见循环末尾）。
         */

        if (执行一批工具(s, &r, 上次签名, sizeof(上次签名), &重复次数, &连续只读,
                          见过, &见过数, 熔断闸)) 出错 = 1;
        else if (只读护栏(s, 连续只读, 只读报警阈, 只读中止阈)) 出错 = 1;
    }

    出错 = 回合收尾(s, 完成, 出错, tools);

    /* 每 N 轮更新交接 */
    if (!出错 && !g_llm_abort && s->cfg->handoff_every > 0 && s->已用轮数 % s->cfg->handoff_every == 0) {
        handoff_update(s);
    }

    回合结束钩子(s, 出错, 最近错误, 最近curl码, 最近http码);
    hooks_state(s, 0);

    return 出错 ? -1 : 0;
}
