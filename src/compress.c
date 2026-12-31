/*
 * compress.c —— 上下文压缩实现
 * 本文件主要函数：
 *   compress_estimate_tokens  估一段消息要多少 token
 *   compress_split           切出要归档的老消息
 *   compress_fold_cursor     折到某个游标（大折 + 写折卡）
 *   compress_render_messages 拼请求时把折过的老消息换成折卡
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "compress.h"
#include "session.h"
#include "util.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>      /* 9.1.30：折前备份要检查 system() 的退出码 */
#include <unistd.h>

/* ============================================================
 * 估算
 * ============================================================ */

int compress_input_budget(const Config *cfg) {
    long long window = (long long)cfg->context_k * 1024;
    if (window < 1) return 1;
    long long reserve = window / 8;
    if (reserve > 8192) reserve = 8192;
    long long available = window - reserve;
    if (cfg->context_budget > 0 && cfg->context_budget < available) return cfg->context_budget;
    return available < INT_MAX ? (int)available : INT_MAX;
}

/* 9.0.11：估算分母自适应。中文实测 1.6~2 字/token，初值 3 只是起手价 */
static double g_分母 = 3.0;

void compress_calibrate(int est, int p_in) {
    if (est <= 0 || p_in <= 0) return;
    double 目标 = 3.0 * (double)est / (double)p_in;
    if (目标 < 3.0) 目标 = 3.0;
    if (目标 > 12.0) 目标 = 12.0;
    g_分母 = g_分母 * 0.8 + 目标 * 0.2;
}

/** 按当前分母把字节数折算成 token（至少 1），清理收益和估算都走这里 */
static int 估算字节(size_t 字节) {
    double d = g_分母 > 0.5 ? g_分母 : 3.0;
    int t = (int)((double)字节 / d);
    return t > 0 ? t : 1;
}

static int 每条估算(cJSON *m) {
    int n = 0;

    cJSON *c = cJSON_GetObjectItem(m, "content");
    if (cJSON_IsString(c) && c->valuestring) n += 估算字节(strlen(c->valuestring));
    else if (cJSON_IsArray(c)) {
        cJSON *seg = NULL;
        cJSON_ArrayForEach(seg, c) {
            cJSON *t = cJSON_GetObjectItem(seg, "text");
            if (cJSON_IsString(t) && t->valuestring) n += 估算字节(strlen(t->valuestring));
            /* 图片是 base64 内联的，不数进去就低估几万 token，压缩永远不触发 */
            cJSON *typ = cJSON_GetObjectItem(seg, "type");
            if (cJSON_IsString(typ) && typ->valuestring && !strcmp(typ->valuestring, "image_url")) {
                cJSON *iu = cJSON_GetObjectItem(seg, "image_url");
                cJSON *u = iu ? cJSON_GetObjectItem(iu, "url") : NULL;
                if (cJSON_IsString(u) && u->valuestring) n += (int)strlen(u->valuestring) / 40;
            }
        }
    }

    /* 工具调用参数也算 */
    cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
    if (cJSON_IsArray(tcs)) {
        cJSON *tc = NULL;
        cJSON_ArrayForEach(tc, tcs) {
            cJSON *fn = cJSON_GetObjectItem(tc, "function");
            if (fn) {
                cJSON *args = cJSON_GetObjectItem(fn, "arguments");
                if (cJSON_IsString(args) && args->valuestring)
                    n += 估算字节(strlen(args->valuestring));
            }
        }
    }
    return n > 0 ? n : 1;
}

int compress_estimate_tokens(cJSON *messages, int from, const char *card) {
    if (!cJSON_IsArray(messages)) return 0;
    int n = cJSON_GetArraySize(messages);
    if (from < 0) from = 0;
    if (from > n) from = n;
    int total = 0;
    /* 折过的老消息不会发出去，只发折卡；从 from 起才是真会进请求的 */
    if (from > 0 && card && *card) total += 估算字节(strlen(card));
    for (int i = from; i < n; i++) {
        cJSON *m = cJSON_GetArrayItem(messages, i);
        if (m) total += 每条估算(m);
    }
    return total;
}

/* ============================================================
 * 清理：截短较早的工具结果
 * ============================================================ */

static char *取内容(cJSON *m) {
    cJSON *c = cJSON_GetObjectItem(m, "content");
    if (cJSON_IsString(c)) return c->valuestring;
    return NULL;
}

/* 一条消息里所有 tool_calls 的工具名，装成字符串数组返回（调用方 cJSON_Delete）。
 * 以前「遍历 tool_calls 取名字」这段在 compress.c/core.c/llm.c/ui.c 抄了 9 份。 */
cJSON *tool_call_names(cJSON *m) {
    if (!m) return NULL;
    cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
    if (!cJSON_IsArray(tcs)) return NULL;
    cJSON *out = cJSON_CreateArray();
    if (!out) return NULL;
    cJSON *tc = NULL;
    cJSON_ArrayForEach(tc, tcs) {
        cJSON *fn = cJSON_GetObjectItem(tc, "function");
        cJSON *nm = fn ? cJSON_GetObjectItem(fn, "name") : NULL;
        if (!cJSON_IsString(nm)) continue;
        cJSON *s = cJSON_CreateString(nm->valuestring);
        if (!s || !cJSON_AddItemToArray(out, s)) { if (s) cJSON_Delete(s); break; }
    }
    if (cJSON_GetArraySize(out) == 0) { cJSON_Delete(out); return NULL; }
    return out;
}

static int 清理工具(cJSON *messages, int keep_tools, int max_chars, int 试算) {
    if (!cJSON_IsArray(messages)) return 0;

    if (keep_tools < 1) keep_tools = 1;
    if (max_chars < 100) max_chars = 100;

    int n = cJSON_GetArraySize(messages);
    if (n == 0) return 0;

    /* 1. 收集所有工具消息的位置和大小 */
    typedef struct { int idx; int size; } Cand;
    Cand *cands = malloc(sizeof(Cand) * (size_t)n);
    if (!cands) return 0;
    int 候选 = 0;
    int 工具总数 = 0;

    for (int i = 0; i < n; i++) {
        cJSON *m = cJSON_GetArrayItem(messages, i);
        cJSON *r = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(r) || strcmp(r->valuestring, "tool") != 0) continue;
        工具总数++;

        char *c = 取内容(m);
        if (!c || (int)strlen(c) <= max_chars) continue;

        /* 保留错误信息：错误后面常要用，不优先压 */
        if (strstr(c, "error") || strstr(c, "Error") || strstr(c, "错误") ||
            strstr(c, "失败") || strstr(c, "退出码 1") || strstr(c, "退出码 2")) {
            continue;
        }

        cands[候选].idx = i;
        cands[候选].size = (int)strlen(c);
        候选++;
    }

    /* 不够多就不用压（保留最近 keep_tools 条） */
    if (工具总数 <= keep_tools || 候选 == 0) {
        free(cands);
        return 0;
    }

    /* 2. 按大小降序排（先压最占地方的，同样代价省最多） */
    for (int i = 0; i < 候选; i++)
        for (int j = i + 1; j < 候选; j++)
            if (cands[j].size > cands[i].size) {
                Cand t = cands[i]; cands[i] = cands[j]; cands[j] = t;
            }

    /* 3. 最近 keep_tools 条工具消息的起始位置，之前的不动 */
    int 最近起点 = n;
    {
        int 计 = 0;
        for (int i = n - 1; i >= 0; i--) {
            cJSON *m = cJSON_GetArrayItem(messages, i);
            cJSON *r = cJSON_GetObjectItem(m, "role");
            if (cJSON_IsString(r) && strcmp(r->valuestring, "tool") == 0) {
                计++;
                if (计 >= keep_tools) { 最近起点 = i; break; }
            }
        }
    }

    /* 4. 逐个压（跳过最近 keep_tools 条里的） */
    int 省下 = 0;
    int 已压 = 0;
    int 要压 = 工具总数 - keep_tools;

    for (int k = 0; k < 候选 && 已压 < 要压; k++) {
        int i = cands[k].idx;
        if (i >= 最近起点) continue;

        cJSON *m = cJSON_GetArrayItem(messages, i);
        char *content = 取内容(m);
        if (!content) continue;

        int 原来 = 估算字节(strlen(content));

        StrBuf sb;
        sb_init(&sb);
        /* 头和尾都按 UTF-8 字符边界切，否则会留下半个汉字 */
        size_t 头 = utf8_safe_len(content, (size_t)max_chars);
        sb_append_len(&sb, content, 头);
        sb_printf(&sb, "\n…（此处省略 %d 字符，完整内容已不保留）",
                  (int)strlen(content) - (int)头);
        if ((int)strlen(content) > max_chars + 120) {
            const char *尾 = content + strlen(content) - 120;
            while (((unsigned char)*尾 & 0xC0) == 0x80) 尾++;
            sb_append(&sb, "\n");
            sb_append(&sb, 尾);
        }

        char *新 = sb_take(&sb);

        /* 9.1.30：头 + 省略标记 + 尾拼出来要是没变短，就别换掉原文 */
        if (strlen(新) >= strlen(content)) { free(新); continue; }

        int 现在 = 估算字节(strlen(新));

        if (试算) {
            省下 += 原来 - 现在;
        } else {
            cJSON *item = cJSON_CreateString(新);
            if (item) {
                cJSON_ReplaceItemInObjectCaseSensitive(m, "content", item);
                省下 += 原来 - 现在;
            }
        }
        free(新);
        已压++;
    }

    free(cands);
    return 省下 > 0 ? 省下 : 0;
}

int compress_clean_tools(cJSON *messages, int keep_tools, int max_chars) {
    return 清理工具(messages, keep_tools, max_chars, 0);
}

/* 只算「清理一次能省多少 token」，不改历史；给缓存收益判断用 */
int compress_clean_savings(cJSON *messages, int keep_tools, int max_chars) {
    return 清理工具(messages, keep_tools, max_chars, 1);
}

/* ============================================================
 * 切分
 * ============================================================ */

/* 这条消息是不是「一个对话单元」的开头（用户消息） */
static int 是用户(cJSON *m) {
    cJSON *r = cJSON_GetObjectItem(m, "role");
    return cJSON_IsString(r) && strcmp(r->valuestring, "user") == 0;
}

/* 这条用户消息是不是归档标记 */
static int 是归档标记(cJSON *m) {
    if (!是用户(m)) return 0;
    char *c = 取内容(m);
    if (!c) return 0;
    return str_starts(c, ARCHIVE_BEGIN);
}

/*
 * 把消息切成单元（每个单元 = 一条用户消息 + 后面跟着的 assistant/tool）。
 * 返回二维索引比较麻烦，这里用「单元起始下标」数组表示。
 */
static int 切单元(cJSON *messages, int **starts, int *count) {
    int n = cJSON_GetArraySize(messages);
    int *arr = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    if (!arr) return -1;
    int k = 0, i = 0;
    cJSON *m;
    cJSON_ArrayForEach(m, messages) {
        if (是用户(m)) arr[k++] = i;
        i++;
    }
    *starts = arr;
    *count = k;
    return 0;
}

int compress_split(cJSON *messages, int keep_turns,
                   cJSON **to_archive, cJSON **keep, int *cut) {
    *to_archive = NULL;
    *keep = NULL;
    if (cut) *cut = 0;

    if (!cJSON_IsArray(messages)) return 0;

    int n = cJSON_GetArraySize(messages);
    if (n == 0) return 0;

    int *starts = NULL;
    int 单元数 = 0;
    if (切单元(messages, &starts, &单元数) != 0) return 0;
    if (单元数 == 0) { free(starts); return 0; }

    /* 把已归档的单元和普通单元分开 */
    int 可归档单元 = 0;
    for (int i = 0; i < 单元数; i++) {
        cJSON *m = cJSON_GetArrayItem(messages, starts[i]);
        if (!是归档标记(m)) 可归档单元++;
    }

    if (可归档单元 <= keep_turns) {
        free(starts);
        return 0;
    }

    int 要归档 = 可归档单元 - keep_turns;

    /* 找到分界点：从第 要归档 个「非标记」单元之后开始保留 */
    int 分界 = 0;
    int 计 = 0;
    for (int i = 0; i < 单元数; i++) {
        cJSON *m = cJSON_GetArrayItem(messages, starts[i]);
        if (是归档标记(m)) continue;
        计++;
        if (计 >= 要归档) {
            /* 下一个单元的起点就是分界 */
            if (i + 1 < 单元数) 分界 = starts[i + 1];
            else 分界 = n;
            break;
        }
    }

    if (分界 <= 0) { free(starts); return 0; }

    cJSON *a = cJSON_CreateArray();
    cJSON *b = cJSON_CreateArray();

    free(starts);
    int i = 0;
    cJSON *m;
    cJSON_ArrayForEach(m, messages) {
        if (!a || !b) break;
        cJSON *dup = cJSON_Duplicate(m, 1);
        if (!dup) break;
        cJSON_AddItemToArray(i < 分界 ? a : b, dup);
        i++;
    }
    if (i != n) {
        cJSON_Delete(a);
        cJSON_Delete(b);
        return 0;
    }

    *to_archive = a;
    *keep = b;
    if (cut) *cut = 分界;
    return 1;
}

/* ============================================================
 * 已有摘要
 * ============================================================ */

char *compress_existing_summary(cJSON *messages) {
    if (!cJSON_IsArray(messages)) return NULL;

    cJSON *m = NULL;
    cJSON_ArrayForEach(m, messages) {
        if (!是归档标记(m)) continue;
        char *c = 取内容(m);
        if (!c) continue;

        const char *start = strstr(c, "以下是要点：");
        if (!start) continue;
        start += strlen("以下是要点：");

        const char *end = strstr(start, ARCHIVE_END);
        if (!end) end = c + strlen(c);

        return str_dup_n(start, (size_t)(end - start));
    }
    return NULL;
}

/* ============================================================
 * 生成摘要提示
 * ============================================================ */

char *compress_make_prompt(cJSON *to_archive, const char *existing_summary,
                           const char *policy, int max_chars) {
    StrBuf 对话;
    sb_init(&对话);

    cJSON *m = NULL;
    int 条 = 0;
    cJSON_ArrayForEach(m, to_archive) {
        if (条 >= 200) break;

        cJSON *r = cJSON_GetObjectItem(m, "role");
        const char *role = cJSON_IsString(r) ? r->valuestring : "";
        char *c_alloc = message_text(m);
        const char *c = *c_alloc ? c_alloc : NULL;

        if (strcmp(role, "user") == 0 && c) {
            int cut = (int)utf8_safe_len(c, 1500);
            sb_printf(&对话, "用户：%.*s\n", cut, c);
        } else if (strcmp(role, "assistant") == 0 && c) {
            int cut = (int)utf8_safe_len(c, 1500);
            sb_printf(&对话, "助手：%.*s\n", cut, c);
        }

        free(c_alloc);

        /* 工具调用只记用了什么 */
        cJSON *名字 = tool_call_names(m);
        for (int k = 0; 名字 && k < cJSON_GetArraySize(名字); k++)
            sb_printf(&对话, "（调用了工具 %s）\n", cJSON_GetArrayItem(名字, k)->valuestring);
        cJSON_Delete(名字);
        条++;
    }

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, "把下面这段旧对话压缩成一份要点摘要。\n\n");

    sb_append(&sb, "## 要求\n");
    if (policy && *policy) {
        sb_append(&sb, policy);
    } else {
        sb_append(&sb, "- 保留：用户的目标和要求、已经做出的决定、改过哪些文件、遇到的问题和解决方式\n");
        sb_append(&sb, "- 丢弃：工具的具体输出、试错过程、重复内容\n");
        sb_append(&sb, "- 用中文写，条目式，尽量短\n");
        sb_append(&sb, "- 不要写客套话，直接给要点\n");
    }
    sb_printf(&sb, "\n- 控制在 %d 字以内\n", max_chars > 0 ? max_chars : 800);

    sb_append(&sb, "\n## 要压缩的对话\n");
    sb_append(&sb, 对话.data ? 对话.data : "");

    if (existing_summary && *existing_summary) {
        sb_append(&sb, "\n\n## 之前已经归档的内容\n");
        sb_append(&sb, existing_summary);
        sb_append(&sb, "\n（请把新内容合并进去，形成一份完整的更新版摘要）\n");
    }

    sb_free(&对话);
    return sb_take(&sb);
}

/* ============================================================
 * 应用归档
 * ============================================================ */

/* 标记只插入独立的保留段。原会话留到归档及新历史全部提交后替换。 */
int compress_add_marker(cJSON *keep, cJSON *archived, const char *summary,
                        int id, const char *summary_rel, const char *origin_rel) {
    int turns = 0;
    cJSON *m;
    cJSON_ArrayForEach(m, archived) if (是用户(m)) turns++;
    char *text = NULL;
    if (asprintf(&text, "%s\n前面有 %d 轮对话已压缩归档（#%d）。以下是要点：\n\n%s"
                 "\n\n摘要文件：%s\n原始消息：%s\n"
                 "要看细节：上下文管理 action=decompress id=%d（恢复原文）"
                 "或 action=search keyword=关键词。\n%s", ARCHIVE_BEGIN, turns, id,
                 summary, summary_rel, origin_rel, id, ARCHIVE_END) < 0) return 0;
    cJSON *msg = cJSON_CreateObject();
    int ok = msg && cJSON_AddStringToObject(msg, "role", "user") &&
             cJSON_AddStringToObject(msg, "content", text) &&
             cJSON_AddNumberToObject(msg, MXY_MESSAGE_TIMESTAMP, time_now_epoch()) &&
             cJSON_InsertItemInArray(keep, 0, msg);
    if (!ok) cJSON_Delete(msg);
    free(text);
    return ok;
}

/* ============================================================
 * 游标式大折（9.0.11）
 *
 * 平时不动前缀（缓存照命中），只在判据触发那一刻把 [折到, cut)
 * 整段折成文本追加到「折卡」，折到 = cut。
 * 发请求时：折卡（role=user）+ messages[折到..末尾) 原样发。
 * ============================================================ */

/* 截到 n 字节，不切坏汉字。返回新分配 */
static char *截字(const char *s, size_t n) {
    if (!s) return str_dup("");
    size_t len = strlen(s);
    if (len <= n) return str_dup(s);
    size_t cut = utf8_safe_len(s, n);
    return str_dup_n(s, cut);
}

/* 换行压成空格：一条消息折成一行，折卡才短 */
static char *压成行(const char *s) {
    if (!s) return str_dup("");
    StrBuf sb;
    sb_init(&sb);
    char 前 = 0;
    for (const char *p = s; *p; p++) {
        char ch = *p;
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            if (前 != ' ' && sb.len) sb_append_char(&sb, ' ');
            前 = ' ';
            continue;
        }
        if (ch == ' ' && 前 == ' ') continue;
        sb_append_char(&sb, ch);
        前 = ch;
    }
    while (sb.len && sb.data[sb.len - 1] == ' ') sb.data[--sb.len] = '\0';
    return sb.data ? sb_take(&sb) : str_dup("");
}

/* 按 tool_call_id 在 messages[0..upto) 里反查工具名（返回指针，不释放） */
static const char *折找工具名(cJSON *messages, int upto, const char *id) {
    if (!id || !*id) return NULL;
    for (int i = 0; i < upto; i++) {
        cJSON *m = cJSON_GetArrayItem(messages, i);
        cJSON *tcs = m ? cJSON_GetObjectItem(m, "tool_calls") : NULL;
        if (!cJSON_IsArray(tcs)) continue;
        cJSON *tc = NULL;
        cJSON_ArrayForEach(tc, tcs) {
            cJSON *cid = cJSON_GetObjectItem(tc, "id");
            if (!cJSON_IsString(cid) || strcmp(cid->valuestring, id)) continue;
            cJSON *fn = cJSON_GetObjectItem(tc, "function");
            cJSON *nm = fn ? cJSON_GetObjectItem(fn, "name") : NULL;
            if (cJSON_IsString(nm)) return nm->valuestring;
        }
    }
    return NULL;
}

/* 从文本里捞 "03-临时/工具原文/xxx.txt" 这个路径，写进 out */
static int 折捞原文路径(const char *s, char *out, size_t n) {
    if (!s) return 0;
    const char *p = strstr(s, "03-临时/工具原文/");
    if (!p) return 0;
    size_t k = 0;
    while (p[k] && k + 1 < n) {
        unsigned char ch = (unsigned char)p[k];
        /* 全角括号/逗号是 3 字节，按字节判断（以前写 '）' 这种宽字符字面量，
         * 在 unsigned char 上比不出来，clang 直接报 character too large） */
        int 全角 = ch == 0xEF && (unsigned char)p[k + 1] == 0xBC &&
                   ((unsigned char)p[k + 2] == 0x89 || (unsigned char)p[k + 2] == 0x8C);
        if (全角 || ch == ' ' || ch == '\n' || ch == '\r' || ch == '"' ||
            ch == '\'' || ch == ']' || ch == ')' || ch == '>' || ch == '|')
            break;
        out[k] = p[k];
        k++;
    }
    out[k] = '\0';
    return k > 0;
}

/* 这条工具结果是不是「摊平看没意义、只留一行」的：长文本 / 已经落过盘的替身 */
static int 折是长结果(const char *c) {
    return c && strlen(c) > 400;
}

/* 折一条消息，追加一行到 sb */
static void 折一条(StrBuf *sb, cJSON *messages, int i) {
    cJSON *m = cJSON_GetArrayItem(messages, i);
    if (!m) return;
    cJSON *rr = cJSON_GetObjectItem(m, "role");
    const char *role = cJSON_IsString(rr) ? rr->valuestring : "";
    char *原 = message_text(m);
    if (!原) 原 = str_dup("");

    if (!strcmp(role, "tool")) {
        cJSON *idj = cJSON_GetObjectItem(m, "tool_call_id");
        const char *id = cJSON_IsString(idj) ? idj->valuestring : NULL;
        const char *tn = id ? 折找工具名(messages, i, id) : NULL;
        char 路径[512] = {0};
        if (折捞原文路径(原, 路径, sizeof(路径))) {
            char *一行 = 压成行(原);
            char *头 = 截字(一行, 60);
            sb_printf(sb, "[m%d] [工具 %s] %s 〔原文已落盘 %s〕\n", i, tn ? tn : "?", 头, 路径);
            free(头);
            free(一行);
        } else if (折是长结果(原)) {
            char *一行 = 压成行(原);
            char *头 = 截字(一行, 120);
            sb_printf(sb, "[m%d] [工具 %s] %s（原 %zu 字）\n", i, tn ? tn : "?", 头, strlen(原));
            free(头);
            free(一行);
        } else {
            char *一行 = 压成行(原);
            sb_printf(sb, "[m%d] [工具 %s] %s\n", i, tn ? tn : "?", 一行);
            free(一行);
        }
    } else if (!strcmp(role, "user")) {
        char *一行 = 压成行(原);
        char *截 = 截字(一行, 1000);
        sb_printf(sb, "[m%d] 用户：%s\n", i, 截);
        free(截);
        free(一行);
    } else if (!strcmp(role, "assistant")) {
        char *一行 = 压成行(原);
        char *截 = 截字(一行, 2000);
        StrBuf 调;
        sb_init(&调);
        cJSON *名字 = tool_call_names(m);
        for (int k = 0; 名字 && k < cJSON_GetArraySize(名字); k++) {
            if (调.len) sb_append(&调, "、");
            sb_append(&调, cJSON_GetArrayItem(名字, k)->valuestring);
        }
        cJSON_Delete(名字);
        if (调.len)
            sb_printf(sb, "[m%d] 我说：%s〔调工具：%s〕\n", i, 截, 调.data);
        else
            sb_printf(sb, "[m%d] 我说：%s\n", i, 截);
        sb_free(&调);
        free(截);
        free(一行);
    } else {
        char *一行 = 压成行(原);
        char *截 = 截字(一行, 500);
        sb_printf(sb, "[m%d] %s：%s\n", i, role[0] ? role : "?", 截);
        free(截);
        free(一行);
    }
    free(原);
}

/* 折卡太长就自我压：留头 + 尾，中间标一句
 * 9.1.1：头从 200 字提到上限的 2/3 —— 头部是旧内容、每轮都一样，
 * 留长一点，下一次折进来时前面这段还是原字节，前缀缓存少废一截。 */
static void 压折卡(StrBuf *sb, size_t 上限) {
    if (!sb || !sb->data || sb->len <= 上限) return;
    size_t 头 = 上限 / 3 * 2;
    if (头 < 400) 头 = 400;
    size_t h = utf8_safe_len(sb->data, 头);
    const char *标记 = "\n…（折卡太长，中间已压掉）…\n";
    size_t 留尾 = 上限 > h + strlen(标记) + 64 ? 上限 - h - strlen(标记) : 64;
    const char *尾 = sb->data + (sb->len > 留尾 ? sb->len - 留尾 : 0);
    while (*尾 && ((unsigned char)*尾 & 0xC0) == 0x80) 尾++;

    StrBuf out;
    sb_init(&out);
    sb_append_len(&out, sb->data, h);
    sb_append(&out, 标记);
    sb_append(&out, 尾);
    sb_free(sb);
    *sb = out;
}

/* 折前把会话 JSON 存一份 .bak-折（只存一次，有就不覆盖） */
static void 折前备份(Session *s) {
    if (!s || !s->sid[0] || strchr(s->sid, '/')) return;
    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2 + 8], bak[MAX_PATH_LEN * 2 + 16];
    config_session_dir(s->cfg, dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/%s.json", dir, s->sid);
    snprintf(bak, sizeof(bak), "%s.bak-折", path);
    if (access(path, F_OK) != 0) return;
    if (access(bak, F_OK) == 0) return;
    /*
     * 9.1.30：先 cp 到 .tmp，成功再 rename。
     * 以前直接 cp 到 .bak-折 且不看返回值：半截备份留在那儿，
     * 后面每次都因为「已经存在」被跳过，永远不更新。
     */
    char tmp[MAX_PATH_LEN * 2 + 24];
    snprintf(tmp, sizeof(tmp), "%s.tmp", bak);
    char *q1 = sh_quote(path), *q2 = sh_quote(tmp);
    StrBuf cmd;
    sb_init(&cmd);
    sb_printf(&cmd, "cp -f %s %s 2>/dev/null", q1, q2);
    int ok = 0;
    if (cmd.data) {
        int rc = system(cmd.data);
        ok = (rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 0);
    }
    sb_free(&cmd);
    free(q1);
    free(q2);
    if (!ok || rename(tmp, bak) != 0) unlink(tmp);
}

int compress_fold_cursor(Session *s, int cut) {
    if (!s || !s->messages) return 0;
    int n = cJSON_GetArraySize(s->messages);
    if (cut > n) cut = n;
    if (cut <= s->折到 || cut <= 0) return 0;

    折前备份(s);

    StrBuf sb;
    sb_init(&sb);
    if (s->折卡 && *s->折卡) {
        sb_append(&sb, s->折卡);
        if (sb.len && sb.data[sb.len - 1] != '\n') sb_append_char(&sb, '\n');
    } else {
        sb_append(&sb, "（以下是较早对话的折叠记录，原文仍在会话文件里；要细节用 上下文管理 search/unfold）\n");
    }
    for (int i = s->折到; i < cut; i++) 折一条(&sb, s->messages, i);

    size_t 上限 = s->cfg && s->cfg->card_max > 0 ? (size_t)s->cfg->card_max : 8000;
    压折卡(&sb, 上限);

    free(s->折卡);
    s->折卡 = sb.data ? sb_take(&sb) : NULL;
    if (!s->折卡) return 0;
    s->折到 = cut;
    return 1;
}

int compress_render_messages(Session *s, cJSON *req) {
    if (!s || !req || !s->messages) return 0;
    int n = cJSON_GetArraySize(s->messages);
    int from = s->折到;
    if (from < 0) from = 0;
    if (from > n) from = n;

    if (from > 0 && s->折卡 && *s->折卡) {
        /* 9.1.1：标记行从卡片开头挪到结尾。
         * 开头的「已折叠到第 N 条」每次都变，等于第一笔就把前缀缓存打断；
         * 挪到末尾后，折卡前面那一大段旧内容字节不变，能继续命中。 */
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, s->折卡);
        sb_append(&sb, "\n［前情摘要到此，已折叠到第 ");
        sb_printf(&sb, "%d", from);
        sb_append(&sb, " 条消息］\n");
        cJSON *卡 = cJSON_CreateObject();
        int ok = 卡 && cJSON_AddStringToObject(卡, "role", "user") &&
                 cJSON_AddStringToObject(卡, "content", sb.data ? sb.data : "") &&
                 cJSON_AddItemToArray(req, 卡);
        sb_free(&sb);
        if (!ok) { if (卡) cJSON_Delete(卡); return 0; }
    }
    for (int i = from; i < n; i++) {
        if (!cJSON_AddItemReferenceToArray(req, cJSON_GetArrayItem(s->messages, i))) return 0;
    }
    return 1;
}
