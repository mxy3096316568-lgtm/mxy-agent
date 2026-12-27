/*
 * compress.c —— 上下文压缩实现
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "compress.h"
#include "core.h"
#include "util.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int 每条估算(cJSON *m) {
    int n = 0;

    cJSON *c = cJSON_GetObjectItem(m, "content");
    if (cJSON_IsString(c) && c->valuestring) n += (int)strlen(c->valuestring) / 3;
    else if (cJSON_IsArray(c)) {
        cJSON *seg = NULL;
        cJSON_ArrayForEach(seg, c) {
            cJSON *t = cJSON_GetObjectItem(seg, "text");
            if (cJSON_IsString(t) && t->valuestring) n += (int)strlen(t->valuestring) / 3;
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
                    n += (int)strlen(args->valuestring) / 3;
            }
        }
    }
    return n > 0 ? n : 1;
}

int compress_estimate_tokens(cJSON *messages) {
    if (!cJSON_IsArray(messages)) return 0;
    int total = 0;
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, messages) total += 每条估算(m);
    return total;
}

double compress_ratio_messages(cJSON *messages, int limit_tokens) {
    if (limit_tokens <= 0) return 0.0;
    return (double)compress_estimate_tokens(messages) / (double)limit_tokens;
}

/* ============================================================
 * 清理：截短较早的工具结果
 * ============================================================ */

static char *取内容(cJSON *m) {
    cJSON *c = cJSON_GetObjectItem(m, "content");
    if (cJSON_IsString(c)) return c->valuestring;
    return NULL;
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

        int 原来 = (int)strlen(content) / 3;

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
        int 现在 = (int)strlen(新) / 3;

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
        cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
        if (cJSON_IsArray(tcs)) {
            cJSON *tc = NULL;
            cJSON_ArrayForEach(tc, tcs) {
                cJSON *fn = cJSON_GetObjectItem(tc, "function");
                cJSON *nm = fn ? cJSON_GetObjectItem(fn, "name") : NULL;
                if (cJSON_IsString(nm)) sb_printf(&对话, "（调用了工具 %s）\n", nm->valuestring);
            }
        }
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
