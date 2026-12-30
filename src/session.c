/*
 * session.c —— 会话与上下文（9.1.21 批 4-1 从 core.c 拆出）
 * session_save / session_load / build_system_prompt / 压缩归档 / 交接
 *   落盘大输出·参数·回复 / 插话 / 图片 / 开场准备 / 用量与压缩观测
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

static int 修历史检查(Session *s, int *ok);


/*
 * 用量出口：每次请求返回后向 ~/.mxy/usage.log 追加一行 JSON。
 *
 * - 追加式：一轮可能发多次请求，覆盖式只会留下最后一次。
 * - 与钩子无关：mxy -p 也要记账，所以写在请求路径里，不写在钩子里。
 * - 只有服务端真的回了 usage 才写；没回就不编造 token 数。
 * - 超过 10MB 滚动成 usage.log.1，旧的那份直接替换。
 */
void 写用量日志(const Session *s, const LLMResult *r) {
    if (!s || !s->cfg || !r) return;
    if (!r->input_tokens_known && !r->output_tokens_known) return;

    const char *h = 家目录();
    if (!h) return;

    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2], old[MAX_PATH_LEN * 2 + 4];
    snprintf(dir, sizeof(dir), "%s/.mxy", h);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/usage.log", dir);
    snprintf(old, sizeof(old), "%s.1", path);

    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= 10 * 1024 * 1024) {
        rename(path, old);   /* 滚动：旧文件已被替换，记账脚本需从新文件重新读 */
    }

    cJSON *o = cJSON_CreateObject();
    if (!o) return;
    cJSON_AddNumberToObject(o, "ts", (double)time(NULL));
    cJSON_AddStringToObject(o, "model", s->cfg->model);
    cJSON_AddNumberToObject(o, "prompt_tokens", r->input_tokens);
    cJSON_AddNumberToObject(o, "completion_tokens", r->output_tokens);
    cJSON_AddNumberToObject(o, "cached_tokens", r->cached_tokens_known ? r->cached_tokens : 0);
    cJSON_AddNumberToObject(o, "reasoning_tokens",
                            r->reasoning_tokens_known ? r->reasoning_tokens : 0);
    cJSON_AddNumberToObject(o, "turn", s->已用轮数);
    cJSON_AddStringToObject(o, "session", s->sid);
    /* 本批工具调用数：量化「一轮里一次发了几个工具」。1 = 单发（费钱）。 */
    cJSON_AddNumberToObject(o, "calls", r->call_count);

    char *js = cJSON_PrintUnformatted(o);
    if (js) {
        StrBuf line;
        sb_init(&line);
        sb_append(&line, js);
        sb_append_char(&line, '\n');
        if (line.data) {
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            if (fd >= 0) {
                size_t left = line.len;
                const char *p = line.data;
                while (left > 0) {              /* 单次追加尽量一次写完 */
                    ssize_t n = write(fd, p, left);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    p += n;
                    left -= (size_t)n;
                }
                close(fd);
            }
        }
        sb_free(&line);
        cJSON_free(js);
    }
    cJSON_Delete(o);
}

/* ============================================================
 * 压缩观测（方案第 0 步，纯记账，不改任何压缩行为）
 *
 * 每次发请求前向 ~/.mxy/compress-obs.log 追加一行 JSON：
 *   ts        时间
 *   est       本地估算 token（compress_estimate_tokens）
 *   msgs      历史消息条数
 *   hash      前缀 hash（除最后一条用户消息外的全部消息，FNV-1a 64）
 *   changed   前缀 hash 跟上一次比有没有变（1/0）
 *   p_in / p_cached / p_miss   上一次请求实际报的 输入 / 命中 / 未命中
 * 超过 10MB 滚动成 compress-obs.log.1。
 */
static unsigned long long g_obs_上次哈希 = 0;
int g_obs_上次输入 = 0;
int g_obs_上次缓存 = 0;

/* 换会话时清掉上一段的观测量：不清的话新会话第一轮就拿老会话的 p_in
 * 当成自己的输入量，一上来就以为已经 42K，直接触发折叠。 */
void 清空观测状态(void) {
    g_obs_上次哈希 = 0;
    g_obs_上次输入 = 0;
    g_obs_上次缓存 = 0;
}

static unsigned long long 前缀哈希(cJSON *arr, int *消息数) {
    unsigned long long h = 1469598103934665603ULL;
    int 共 = arr ? cJSON_GetArraySize(arr) : 0;
    if (消息数) *消息数 = 共;
    for (int i = 0; i < 共; i++) {
        if (i == 共 - 1) break;   /* 最后一条是本轮刚加的用户消息，不算前缀 */
        cJSON *m = cJSON_GetArrayItem(arr, i);
        char *js = cJSON_PrintUnformatted(m);
        if (js) {
            for (const unsigned char *q = (const unsigned char *)js; *q; q++) {
                h ^= (unsigned long long)(*q);
                h *= 1099511628211ULL;
            }
            cJSON_free(js);
        }
        h ^= 0xFFULL;
        h *= 1099511628211ULL;
    }
    return h;
}

void 写压缩观测(Session *s) {
    if (!s) return;
    const char *hm = 家目录();
    if (!hm) return;

    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2], old[MAX_PATH_LEN * 2 + 4];
    snprintf(dir, sizeof(dir), "%s/.mxy", hm);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/compress-obs.log", dir);
    snprintf(old, sizeof(old), "%s.1", path);

    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= 10 * 1024 * 1024) rename(path, old);

    int 消息数 = 0;
    unsigned long long 哈希 = 前缀哈希(s->messages, &消息数);
    int 变了 = (g_obs_上次哈希 && g_obs_上次哈希 != 哈希) ? 1 : 0;
    long long 估算 = compress_estimate_tokens(s->messages, s->折到, s->折卡);

    cJSON *o = cJSON_CreateObject();
    if (!o) return;
    cJSON_AddNumberToObject(o, "ts", (double)time(NULL));
    cJSON_AddNumberToObject(o, "est", (double)估算);
    cJSON_AddNumberToObject(o, "msgs", 消息数);
    char hb[32];
    snprintf(hb, sizeof(hb), "%llu", 哈希);
    cJSON_AddStringToObject(o, "hash", hb);
    cJSON_AddNumberToObject(o, "changed", 变了);
    cJSON_AddNumberToObject(o, "p_in", g_obs_上次输入);
    cJSON_AddNumberToObject(o, "p_cached", g_obs_上次缓存);
    cJSON_AddNumberToObject(o, "p_miss", g_obs_上次输入 - g_obs_上次缓存);
    cJSON_AddNumberToObject(o, "fold", s->折到 > 0 ? 1 : 0);
    cJSON_AddNumberToObject(o, "fold_to", s->折到);
    cJSON_AddNumberToObject(o, "card_len", s->折卡 ? (double)strlen(s->折卡) : 0.0);

    char *js = cJSON_PrintUnformatted(o);
    if (js) {
        StrBuf line;
        sb_init(&line);
        sb_append(&line, js);
        sb_append_char(&line, '\n');
        if (line.data) {
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            if (fd >= 0) {
                size_t left = line.len;
                const char *q = line.data;
                while (left > 0) {
                    ssize_t n = write(fd, q, left);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    q += n;
                    left -= (size_t)n;
                }
                close(fd);
            }
        }
        sb_free(&line);
        cJSON_free(js);
    }
    cJSON_Delete(o);
    g_obs_上次哈希 = 哈希;
}

static int 是内容审核错(const char *err);

/* 把错误归类成枚举，钩子不用解析中文（8.4.26 按审查报告重排）。 */
const char *错误种类(const char *err, int curl码, int http码, int 中断) {
    if (中断) return "aborted";
    if (err && strstr(err, "中断")) return "aborted";
    if (是内容审核错(err)) return "moderation";
    if (curl码 == 28) return "timeout";

    switch (curl码) {
        case 5: case 6: case 7: case 16: case 18: case 35:
        case 52: case 55: case 56: case 92: case 95: case 96:
            return "network";
    }

    switch (http码) {
        case 401: case 403: return "auth";
        case 404: return "endpoint";
        case 408: return "timeout";
        case 429: return "ratelimit";
    }
    if (http码 >= 500 && http码 < 600) return "server";
    if (err && (strstr(err, "证书") || strstr(err, "certificate") || strstr(err, "SSL")))
        return "tls";
    if (err && strstr(err, "断流")) return "network";
    return "unknown";
}

/*
 * 把服务端 / curl 的英文报错翻成人话。
 * 认不出来的原样显示，不乱猜；原文一律附在【原始信息】里。
 */
void 错误说人话(const char *err, char *out, size_t n) {
    if (!err) err = "";
    if (!*err) { snprintf(out, n, "未知错误"); return; }

    if (是内容审核错(err)) {
        snprintf(out, n,
            "被服务端内容审核拦了（不是你这句话本身的问题）。\n"
            "多半是历史里的某段工具输出带了敏感词，之后每条请求都会带上它。\n"
            "恢复：/new 开新会话，或 /compress 压掉旧历史。");
        return;
    }
    if (strstr(err, "Could not resolve host") || strstr(err, "退出码 6"))
        { snprintf(out, n, "域名解析失败：检查 ENDPOINT 域名、手机网络或 DNS。"); return; }
    if (strstr(err, "Failed to connect") || strstr(err, "Could not connect") ||
        strstr(err, "退出码 7")) {
        /* 把 curl 报的毫秒数换算成人话，方便判断是不是代理/VPN 的问题 */
        const char *after = strstr(err, "after ");
        if (after) {
            long ms = 0;
            for (const char *q = after + 6; *q >= '0' && *q <= '9'; q++) ms = ms * 10 + (*q - '0');
            if (ms > 1000)
                snprintf(out, n,
                    "连不上服务器（等了 %ld 秒才失败）：手机网络断了，"
                    "或代理/VPN 掉线，或接口地址/端口不对。", ms / 1000);
            else
                snprintf(out, n, "连不上服务器：网络断了，或接口地址/端口不对。");
            return;
        }
        snprintf(out, n, "连不上服务器：网络断了，或接口地址/端口不对。");
        return;
    }
    if (strstr(err, "Connection timed out") || strstr(err, "Resolving timed out")) {
        snprintf(out, n,
            "连接超时：规定时间内没和服务器建立连接。\n"
            "多半是手机网络或代理/VPN 的问题；代理走 fake-IP 时尤其常见。"
            "可以在 配置/config.txt 调大 CONNECT_TIMEOUT。");
        return;
    }
    if (strstr(err, "timed out") || strstr(err, "timeout") || strstr(err, "退出码 28"))
        { snprintf(out, n, "请求超时：服务器太久没回应，稍后重试或换接口。"); return; }
    if (strstr(err, "SSL") || strstr(err, "certificate"))
        { snprintf(out, n, "HTTPS 证书校验失败：系统时间不对，或接口证书有问题。"); return; }
    if (strstr(err, "HTTP 401") || strstr(err, "API_KEY"))
        { snprintf(out, n, "API Key 无效或没填：检查 配置/config.txt 的 API_KEY。"); return; }
    if (strstr(err, "HTTP 403"))
        { snprintf(out, n, "被拒绝访问（403）：Key 没权限、余额不足，或模型没开通。"); return; }
    if (strstr(err, "HTTP 404"))
        { snprintf(out, n, "接口地址不对（404）：ENDPOINT 要写到 /chat/completions。"); return; }
    if (strstr(err, "HTTP 429") || strstr(err, "rate limit"))
        { snprintf(out, n, "请求太频繁（429）：等一会儿再发。"); return; }
    if (strstr(err, "HTTP 5"))
        { snprintf(out, n, "服务端自己出错了（5xx）：不是你这边的问题，等它恢复或换接口。"); return; }
    if (strstr(err, "断流"))
        { snprintf(out, n, "连接中途断了：内容可能只到一半，重新发一次即可。"); return; }
    if (strstr(err, "不是流式数据"))
        { snprintf(out, n, "接口返回的不是流式格式：ENDPOINT 或模型名可能不对。"); return; }

    snprintf(out, n, "%s", err);
}

static int 是内容审核错(const char *err) {
    if (!err || !*err) return 0;
    return strstr(err, "inappropriate") || strstr(err, "DataInspectionFailed") ||
           strstr(err, "data_inspection") || strstr(err, "content_filter") ||
           strstr(err, "content policy");
}

static int save_messages(Session *s, cJSON *messages) {
    int changed = 0;
    int rc = memory_save_version(s->cfg, s->sid, messages, s->title, &s->文件版本, &changed,
                                 &s->文件内容哈希, s->折到, s->折卡, s->折后输入);

    /*
     * 不做自动备份（用户自己整包备份工作区）。
     * 只有“真的被别的进程/工具改过”才提示一次，且只说人话，不再提 .external 文件。
     */
    if (changed && !s->文件被外部改过 && s->cb.on_text) {
        long 别 = memory_other_instance(s->cfg);
        char buf[320];
        if (别)
            snprintf(buf, sizeof(buf),
                     "这个会话正被另一个 MXY（进程 %ld）同时写入，已用当前窗口的内容覆盖。"
                     "建议只留一个窗口。", 别);
        else
            snprintf(buf, sizeof(buf),
                     "会话文件在磁盘上被改过，已用当前内容覆盖（不做自动备份）。");
        s->cb.on_text("系统", buf, s->cb.ud);
    }
    if (changed) s->文件被外部改过 = 1;
    return rc;
}

int session_save(Session *s) {
    if (!s) return -1;
    int rc = save_messages(s, s->messages);
    if (rc == 0) s->保存待重试 = 0;
    return rc;
}

int session_load(Session *s, const char *sid) {
    if (!s || (s->保存待重试 && session_save(s))) return -1;
    Session next = { .cfg = s->cfg, .cb = s->cb, .上下文上限 = 预算tokens(s->cfg) };
    cJSON *root = memory_load_version(s->cfg, sid, &next.文件版本);
    if (!root) return -1;
    /* Detach the independently parsed array. No alias to the active history. */
    next.messages = cJSON_DetachItemFromObjectCaseSensitive(root, "消息");
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "标题"));
    snprintf(next.title, sizeof(next.title), "%s", title ? title : "（无标题）");
    snprintf(next.sid, sizeof(next.sid), "%s", sid);
    snprintf(next.当前工程, sizeof(next.当前工程), "%s", s->当前工程);
    cJSON *fz = cJSON_GetObjectItemCaseSensitive(root, "折到");
    if (cJSON_IsNumber(fz)) next.折到 = fz->valueint;
    const char *fk = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "折卡"));
    if (fk && *fk) next.折卡 = str_dup(fk);
    cJSON *fg = cJSON_GetObjectItemCaseSensitive(root, "折后输入");
    if (cJSON_IsNumber(fg)) next.折后输入 = fg->valueint;
    cJSON_Delete(root);
    next.标题已生成 = 1;
    int ok;
    int repaired = 修历史检查(&next, &ok);
    int 折了图 = ok ? 折叠全部图(next.messages) : 0;
    if (!ok || ((repaired || 折了图) && session_save(&next) != 0)) {
        cJSON_Delete(next.messages);
        return -1;
    }
    cJSON *m;
    cJSON_ArrayForEach(m, next.messages) {
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(m, "role")), "user")) next.已用轮数++;
    }
    next.交接已注入 = cJSON_GetArraySize(next.messages) != 0;
    清空观测状态();
    cJSON_Delete(s->messages);
    free(s->折卡);
    *s = next;
    if (repaired && s->cb.on_text)
        s->cb.on_text("系统", "已修复历史里未完成的工具调用（补了占位结果）", s->cb.ud);
    return 0;
}

/* ============================================================
 * 系统提示词
 * ============================================================ */

char *build_system_prompt(Config *cfg, Session *s) {
    /*
     * 只放「用户不改就不变」的内容。
     *
     * 每轮会变的东西（当前工程、交接、快照、Skill 全文）一律不放这里，
     * 否则会让整个对话历史的 prompt cache 前缀失效。
     *
     * 那些东西走：
     *   当前工程 → 每轮附在 user 消息前
     *   交接     → 第一轮注入一次到历史
     *   快照     → AI 需要时自己调 列目录
     *   Skill    → 只放索引，正文按需读
     */
    (void)s;
    StrBuf sb;
    sb_init(&sb);

    char *段 = NULL;

    /*
     * 这四份配置里允许写 <!-- 注释 -->：只给你自己看，
     * 拼进提示词前会去掉，不占 token。
     */

    /* 1. 人设 */
    段 = config_read_prompt(cfg);
    if (段) {
        char *净 = strip_html_comments(段);
        if (*净) { sb_append(&sb, 净); sb_append(&sb, "\n\n"); }
        free(净);
    }
    free(段);

    /* 2. 行为规则 */
    段 = config_read_text(cfg, "规则.md", NULL);
    if (段) {
        char *净 = strip_html_comments(段);
        if (*净) { sb_append(&sb, 净); sb_append(&sb, "\n\n"); }
        free(净);
    }
    free(段);

    /* 3. 工作区说明 */
    段 = config_read_text(cfg, "工作区.txt", NULL);
    if (段) {
        char *净 = strip_html_comments(段);
        if (*净) { sb_append(&sb, 净); sb_append(&sb, "\n\n"); }
        free(净);
    }
    free(段);

    /* 4. 压缩策略：全文只在真压缩时读；这里只给一句提示，省每轮 token */
    sb_append(&sb, "上下文快满时用「上下文管理」工具压缩或检索，"
                   "详细规则在 05-交接/上下文 里。\n\n");

    /* 5. Skill 索引（只名字+一句话） */
    段 = skills_read_index(cfg);
    if (段 && *段) { sb_append(&sb, 段); sb_append(&sb, "\n\n"); }
    free(段);

    /* 6. 工具包索引 */
    段 = kits_index_text(cfg);
    if (段 && *段) { sb_append(&sb, 段); sb_append(&sb, "\n"); }
    free(段);

    return sb_take(&sb);
}


/* ============================================================
 * 压缩
 * ============================================================ */

long long session_context_used(Session *s) {
    /* 上游报的 usage 看不到本地图片体积；取本地估算和上游 usage 的较大值，
     * 图多了压缩阈值才会真触发。 */
    /* 只数真会发出去的部分（折卡 + messages[折到..]）：
     * 数整个数组会把已折叠的老消息算进去，折叠后虚高两倍，
     * 连带 context_ratio 虚高、清理门槛抬高、calibrate 把分母越推越大。 */
    long long 本地 = compress_estimate_tokens(s->messages, s->折到, s->折卡);
    if (s->有请求用量 || s->上下文tokens > 0)
        return s->上下文tokens > 本地 ? (long long)s->上下文tokens : 本地;
    return 本地;
}

double session_context_ratio(Session *s) {
    return (double)session_context_used(s) / 预算tokens(s->cfg);
}

static int session_clean(Session *s) {
    return compress_clean_tools(s->messages, s->cfg->clean_keep_tools,
                                s->cfg->clean_max_chars);
}

static int 找cut(Session *s, int 保留轮) {
    if (!s || !s->messages) return 0;
    if (保留轮 < 1) 保留轮 = 1;
    int n = cJSON_GetArraySize(s->messages);
    int 见 = 0;
    for (int i = n - 1; i >= 0; i--) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *ro = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(ro) || strcmp(ro->valuestring, "user") != 0) continue;
        /* 归档标记/折卡那条不算一轮 */
        cJSON *ct = cJSON_GetObjectItem(m, "content");
        if (cJSON_IsString(ct) && ct->valuestring && str_starts(ct->valuestring, ARCHIVE_BEGIN)) continue;
        见++;
        if (见 >= 保留轮) return i;
    }
    return 0;
}

static int 找cut(Session *s, int 保留轮);

int session_compress_auto(Session *s) {
    double r = session_context_ratio(s);
    int 做了 = 0;

    /* 9.0.11 游标式大折：上一次真请求的 input tokens 过线就折一次（攒够了才折）
     *
     * 9.1.1：折完必须再涨够 FOLD_GROWTH 才允许折第二次。
     * 折一次会把折卡和后半段历史整个改写，服务端前缀缓存从那里断掉；
     * 一晚上连折 8 次，命中率就一路掉到 11%。给了增长门槛，折完能稳一段。 */
    {
        int p_in = g_obs_上次输入 > 0 ? g_obs_上次输入 : s->输入;
        int 增长门槛 = s->cfg->fold_growth > 0 ? s->cfg->fold_growth : 0;
        int 涨够了 = (s->折后输入 <= 0) || (p_in - s->折后输入 >= 增长门槛);
        if (p_in >= s->cfg->fold_tokens && 涨够了) {
            int 保留轮 = s->cfg->fold_keep_turns > 0 ? s->cfg->fold_keep_turns : 3;
            int cut = 找cut(s, 保留轮);
            if (cut > s->折到 && compress_fold_cursor(s, cut)) {
                s->折后输入 = p_in;
                存盘(s);
                if (s->cb.on_tool) {
                    char b[128];
                    snprintf(b, sizeof(b), "上下文折到第 %d/%d 条", s->折到,
                             cJSON_GetArraySize(s->messages));
                    s->cb.on_tool("上下文折叠", b, s->cb.ud);
                }
                return 1;
            }
        }
    }

    /*
     * 第一级：清理。
     * 清理会改写历史里的旧工具输出，改动点之后的前缀缓存全部失效。
     * 所以设一道冷却：距上次清理新增不到 CLEAN_INTERVAL 条消息就不再动，
     * 宁可多留一点旧输出，也不要把 95% 的缓存打成 25%。
     */
    int 消息数 = cJSON_GetArraySize(s->messages);
    int 冷却 = s->cfg->clean_interval > 0 ? s->cfg->clean_interval : 8;
    int 该清理 = (s->上次清理消息数 == 0) || (消息数 - s->上次清理消息数 >= 冷却);

    if (r >= s->cfg->clean_at && 该清理) {
        /*
         * 缓存收益判断（8.3）：
         * 清理会从第一条被改的消息开始让服务端缓存前缀失效。
         * 如果省下来的 token 还不到当前上下文的 8%（至少 3000），
         * 这一刀下去是亏的：下次请求要多付一大段未命中。
         * 只有快到归档线（r >= archive_at）时才无条件清理，避免真溢出。
         */
        long long 已用 = session_context_used(s);
        int 预计 = compress_clean_savings(s->messages,
                                           s->cfg->clean_keep_tools,
                                           s->cfg->clean_max_chars);
        int 门槛 = (int)(已用 / 12);  /* 两个 int 计数之和除以 12 可安全放入 int */
        if (门槛 < 3000) 门槛 = 3000;

        /* 放在判断之前是有意的：这一轮即使因为「省得不够」被跳过，
         * 也算评估过一次，冷却归零，要再等 CLEAN_INTERVAL 条消息才会重算。 */
        s->上次清理消息数 = 消息数;

        if (r < s->cfg->archive_at && 预计 < 门槛) {
            if (s->cb.on_tool) {
                char buf[160];
                snprintf(buf, sizeof(buf),
                         "清理只省约 %d token（门槛 %d），为保缓存先跳过", 预计, 门槛);
                s->cb.on_tool("上下文清理", buf, s->cb.ud);
            }
        } else {
            int saved = session_clean(s);
            if (saved > 0) 做了 = 1;
            if (saved > 0 && s->cb.on_tool) {
                char buf[128];
                snprintf(buf, sizeof(buf), "清理旧工具输出，省约 %d token", saved);
                s->cb.on_tool("上下文清理", buf, s->cb.ud);
            }
            r = session_context_ratio(s);
        }
    }

    /* 第二级：归档 */
    if (r >= s->cfg->archive_at) {
        /* 同一批内容不反复压 */
        if (cJSON_GetArraySize(s->messages) > s->上次归档消息数) {
            if (session_archive(s, NULL)) 做了 = 1;
        }
    }
    return 做了;
}

/* 本地取消息内容 */
static char *本地取内容(cJSON *m) {
    cJSON *c = cJSON_GetObjectItem(m, "content");
    if (cJSON_IsString(c)) return c->valuestring;
    return NULL;
}

/*
 * 归档前先落盘：把「用户提的要求」和「改过的文件」写进交接目录。
 * 不调模型，纯本地提取。这样即使摘要丢信息，原始记录还在。
 */
static void 写压缩快照(Session *s, cJSON *to_archive) {
    char dir[MAX_PATH_LEN];
    config_handoff_dir(s->cfg, dir, sizeof(dir));
    mkdir_p(dir);
    char *path = path_join(dir, "压缩快照.md");

    StrBuf sb;
    sb_init(&sb);

    char ts[32];
    time_now_str(ts, sizeof(ts));
    sb_printf(&sb, "\n## 压缩快照 %s\n\n", ts);

    /* 用户提的要求 */
    sb_append(&sb, "### 这一段的用户要求\n");
    int 计 = 0;
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, to_archive) {
        cJSON *r = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(r) || strcmp(r->valuestring, "user") != 0) continue;
        char *c = 本地取内容(m);
        if (!c || !*c) continue;
        if (str_starts(c, ARCHIVE_BEGIN)) continue;
        char *one = utf8_truncate_dup(c, 200);
        sb_printf(&sb, "- %s\n", one);
        free(one);
        if (++计 >= 10) break;
    }
    if (计 == 0) sb_append(&sb, "-（无）\n");

    /* 改过的文件 */
    sb_append(&sb, "\n### 改过的文件\n");
    int 文件数 = 0;
    cJSON_ArrayForEach(m, to_archive) {
        cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
        if (!cJSON_IsArray(tcs)) continue;
        cJSON *tc = NULL;
        cJSON_ArrayForEach(tc, tcs) {
            cJSON *fn = cJSON_GetObjectItem(tc, "function");
            cJSON *nm = fn ? cJSON_GetObjectItem(fn, "name") : NULL;
            cJSON *args = fn ? cJSON_GetObjectItem(fn, "arguments") : NULL;
            if (!cJSON_IsString(nm) || !cJSON_IsString(args)) continue;
            if (strcmp(nm->valuestring, "写文件") && strcmp(nm->valuestring, "改文件")) continue;

            cJSON *a = cJSON_Parse(args->valuestring);
            if (a) {
                const char *p2 = arg_str(a, "path", NULL);
                if (p2) { sb_printf(&sb, "- %s\n", p2); 文件数++; }
                cJSON_Delete(a);
            }
        }
    }
    if (文件数 == 0) sb_append(&sb, "-（无）\n");

    FILE *f = fopen(path, "a");
    if (f) { fputs(sb.data ? sb.data : "", f); fclose(f); }
    sb_free(&sb);
    free(path);
}

static int 下一个上下文编号(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    long max = 0;
    struct dirent *e;
    errno = 0;
    while ((e = readdir(d))) {
        char *end;
        long value = strtol(e->d_name, &end, 10);
        if (!strcmp(end, "-摘要.md") && value > max) max = value;
    }
    int ok = errno == 0 && max < INT_MAX;
    closedir(d);
    return ok ? (int)max + 1 : 0;
}

/* The workspace lock covers numbering and commit across distinct sessions. */
static int commit_archive(Session *s, cJSON *archived, cJSON *keep, const char *summary) {
    char summary_dir[MAX_PATH_LEN * 2], raw_dir[MAX_PATH_LEN * 2];
    snprintf(summary_dir, sizeof(summary_dir), "%s/05-交接/上下文", s->cfg->workspace);
    snprintf(raw_dir, sizeof(raw_dir), "%s/.会话/原文", s->cfg->workspace);
    if (mkdir_p(summary_dir) || mkdir_p(raw_dir)) return 0;
    int lock = memory_lock_target(summary_dir);
    if (lock < 0) return 0;
    int id = 下一个上下文编号(summary_dir);
    int ok = 0, wrote_raw = 0, wrote_summary = 0;
    char summary_rel[128], raw_rel[512], summary_path[MAX_PATH_LEN * 2], raw_path[MAX_PATH_LEN * 2];
    char *raw = NULL, *doc = NULL;
    while (id > 0) {
        snprintf(raw_rel, sizeof(raw_rel), ".会话/原文/%s-%04d.json", s->sid, id);
        snprintf(raw_path, sizeof(raw_path), "%s/%s", s->cfg->workspace, raw_rel);
        struct stat st;
        if (lstat(raw_path, &st) != 0) {
            if (errno != ENOENT) goto done;
            break;
        }
        if (id == INT_MAX) goto done;
        id++;
    }
    snprintf(summary_rel, sizeof(summary_rel), "05-交接/上下文/%04d-摘要.md", id);
    snprintf(summary_path, sizeof(summary_path), "%s/%s", s->cfg->workspace, summary_rel);
    if (!id || !compress_add_marker(keep, archived, summary, id, summary_rel, raw_rel)) goto done;
    raw = cJSON_PrintUnformatted(archived);
    if (!raw || asprintf(&doc, "# 上下文压缩 #%d\n\n- 会话：%s\n- 消息数：%d\n\n## 摘要\n\n%s\n",
                         id, s->sid, cJSON_GetArraySize(archived), summary) < 0) goto done;
    /* Publish summary first to reserve the id even if the process stops mid-commit. */
    if (memory_atomic_write(summary_path, doc, strlen(doc))) goto done;
    wrote_summary = 1;
    if (memory_atomic_write(raw_path, raw, strlen(raw))) goto done;
    wrote_raw = 1;
    ok = save_messages(s, keep) == 0;
done:
    if (!ok && wrote_raw) unlink(raw_path);
    if (!ok && wrote_summary) unlink(summary_path);
    cJSON_free(raw);
    free(doc);
    close(lock);
    return ok;
}

static int append_text_message(cJSON *req, const char *role, const char *content) {
    cJSON *msg = cJSON_CreateObject();
    if (content && msg && cJSON_AddStringToObject(msg, "role", role) &&
        cJSON_AddStringToObject(msg, "content", content) && cJSON_AddItemToArray(req, msg)) return 1;
    cJSON_Delete(msg);
    return 0;
}

int session_archive_with(Session *s, const char *强调, int keep) {
    cJSON *to_archive = NULL;
    cJSON *keep_msgs = NULL;
    if (keep < 2) keep = s->cfg->keep_turns;
    if (!compress_split(s->messages, keep,
                        &to_archive, &keep_msgs, NULL)) {
        return 0;
    }

    char *existing = compress_existing_summary(s->messages);
    char *policy = config_read_text(s->cfg, "压缩.md", NULL);

    StrBuf pol;
    sb_init(&pol);
    if (policy) sb_append(&pol, policy);
    if (强调 && *强调) {
        sb_append(&pol, "\n\n## 本次特别注意\n");
        sb_append(&pol, 强调);
    }

    char *prompt = compress_make_prompt(to_archive, existing, pol.data,
                                        s->cfg->summary_max_chars);
    sb_free(&pol);
    free(policy);
    free(existing);

    /* 造一个临时请求：system + 摘要指令 */
    cJSON *req = cJSON_CreateArray();
    int ready = req && append_text_message(req, "system", "你负责把对话压缩成要点摘要。只输出摘要正文。") &&
                append_text_message(req, "user", prompt);
    free(prompt);
    if (!ready) {
        cJSON_Delete(req);
        cJSON_Delete(to_archive);
        cJSON_Delete(keep_msgs);
        return 0;
    }

    LLMResult r;
    int rc = llm_chat(s->cfg, req, NULL, NULL, NULL, NULL, &r);
    cJSON_Delete(req);
    写用量日志(s, &r);

    int 成功 = 0;
    if (rc == 0 && r.content.len > 0 && commit_archive(s, to_archive, keep_msgs, r.content.data)) {
        cJSON_Delete(s->messages);
        s->messages = keep_msgs;
        keep_msgs = NULL;
        s->上次归档消息数 = cJSON_GetArraySize(s->messages);
        /*
         * 归档已经把老消息写成摘要，数组也砍成新的了 —— 折叠游标必须一起清零。
         * 不清的话「折到」还是老数组的下标（比如 295），而 messages 只剩 20 条，
         * compress_render_messages 里 from 被夹到 20，发出去的只有折卡，历史全丢。
         */
        s->折到 = 0;
        s->折后输入 = 0;
        free(s->折卡);
        s->折卡 = NULL;
        成功 = 1;
        写压缩快照(s, to_archive);

        /* 额外写一份到 05-交接/归档记录.md */
        char hdir[MAX_PATH_LEN];
        config_handoff_dir(s->cfg, hdir, sizeof(hdir));
        mkdir_p(hdir);
        char *path = path_join(hdir, "归档记录.md");

        StrBuf rec;
        sb_init(&rec);
        if (!file_exists(path)) {
            sb_append(&rec, "# 上下文归档记录\n\n每次自动压缩的摘要都记在这里。\n");
        }
        char ts[32];
        time_now_str(ts, sizeof(ts));
        sb_printf(&rec, "\n## %s\n\n%s\n", ts, r.content.data);

        FILE *f = fopen(path, "a");
        if (f) {
            fputs(rec.data ? rec.data : "", f);
            fclose(f);
        }
        sb_free(&rec);
        free(path);
    }

    llm_result_free(&r);
    if (to_archive) cJSON_Delete(to_archive);
    if (keep_msgs) cJSON_Delete(keep_msgs);
    return 成功;
}

int session_archive(Session *s, const char *强调) {
    return session_archive_with(s, 强调, s->cfg->keep_turns);
}

/* ============================================================
 * 可逆压缩：状态 / 搜索 / 解压
 * ============================================================ */

/* 从标记里取 "键：值" 的值（到行尾） */
static int 取标记值(const char *text, const char *键, char *out, size_t n) {
    if (!text || !键) return 0;
    const char *p = strstr(text, 键);
    if (!p) return 0;
    p += strlen(键);
    if (*p == ':') p++;
    else if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBC &&
             (unsigned char)p[2] == 0x9A) p += 3;   /* 全角冒号 */
    while (*p == ' ') p++;
    size_t i = 0;
    while (*p && *p != '\n' && i + 1 < n) out[i++] = *p++;
    out[i] = '\0';
    return i > 0;
}

int session_decompress(Session *s, int id, char *err, size_t errlen) {
    if (id <= 0) { if (err) snprintf(err, errlen, "编号无效"); return 0; }

    char expected[512];
    snprintf(expected, sizeof(expected), ".会话/原文/%s-%04d.json", s->sid, id);

    int n = cJSON_GetArraySize(s->messages);
    for (int i = 0; i < n; i++) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *r = cJSON_GetObjectItem(m, "role");
        cJSON *c = cJSON_GetObjectItem(m, "content");
        if (!cJSON_IsString(r) || strcmp(r->valuestring, "user")) continue;
        if (!cJSON_IsString(c) || !str_starts(c->valuestring, ARCHIVE_BEGIN)) continue;
        char 相对[512] = {0};
        if (!取标记值(c->valuestring, "原始消息", 相对, sizeof(相对))) {
            if (err) snprintf(err, errlen, "标记里没有原始消息路径");
            return 0;
        }

        if (strcmp(expected, 相对)) continue;
        char *全 = path_join(s->cfg->workspace, 相对);
        size_t bytes;
        char *content = read_file(全, &bytes);
        free(全);
        if (!content) { if (err) snprintf(err, errlen, "读不到原文：%s", 相对); return 0; }

        cJSON *arr = memchr(content, 0, bytes) ? NULL : cJSON_ParseWithOpts(content, NULL, 1);
        free(content);
        if (!memory_valid_messages(arr) || cJSON_GetArraySize(arr) == 0) {
            cJSON_Delete(arr);
            if (err) snprintf(err, errlen, "原文不是合法消息数组");
            return 0;
        }

        cJSON *next = cJSON_Duplicate(s->messages, 1);
        if (next) {
            cJSON_DeleteItemFromArray(next, i);
            while (arr->child) cJSON_InsertItemInArray(next, i++, cJSON_DetachItemFromArray(arr, 0));
        }
        cJSON_Delete(arr);
        if (!next || save_messages(s, next)) {
            cJSON_Delete(next);
            if (err) snprintf(err, errlen, "无法提交恢复后的会话");
            return 0;
        }
        cJSON_Delete(s->messages);
        s->messages = next;
        return 1;
    }

    if (err) snprintf(err, errlen, "当前对话里没有 #%d 这个压缩区间", id);
    return 0;
}

char *session_search_context(Session *s, const char *kw, int limit) {
    StrBuf out;
    sb_init(&out);
    if (limit <= 0) limit = 40;

    const char *相对目录[] = {"05-交接/上下文", ".会话/原文", "05-交接", "03-临时/工具原文"};
    int 命中 = 0;

    for (int d = 0; d < 4 && 命中 < limit; d++) {
        char 目录[MAX_PATH_LEN];
        snprintf(目录, sizeof(目录), "%s/%s", s->cfg->workspace, 相对目录[d]);
        char **names = NULL;
        int n = 0;
        if (list_dir(目录, &names, &n) != 0) continue;

        for (int i = 0; i < n && 命中 < limit; i++) {
            char *全 = path_join(目录, names[i]);
            size_t len = 0;
            char *content = read_file(全, &len);
            free(全);
            if (!content) continue;
            if (len > 2 * 1024 * 1024) { free(content); continue; }

            char *save = NULL;
            int 行号 = 0;
            for (char *line = strtok_r(content, "\n", &save); line;
                 line = strtok_r(NULL, "\n", &save)) {
                行号++;
                if (strstr(line, kw)) {
                    char *短 = utf8_truncate_dup(line, 220);
                    sb_printf(&out, "%s/%s:%d  %s\n", 相对目录[d], names[i], 行号, 短);
                    free(短);
                    if (++命中 >= limit) break;
                }
            }
            free(content);
        }
        free_list(names, n);
    }

    if (命中 == 0) sb_printf(&out, "没找到包含「%s」的压缩记录", kw);
    return sb_take(&out);
}

char *session_context_status(Session *s) {
    StrBuf sb;
    sb_init(&sb);

    int 上限 = 预算tokens(s->cfg);
    long long 已用 = session_context_used(s);

    sb_printf(&sb, "上下文预算：%d token\n", 上限);
    sb_printf(&sb, "%s：%lld token（约 %.1f%%）\n", s->有请求用量 ? "上次请求" : "历史估算", 已用,
              上限 > 0 ? (double)已用 / 上限 * 100 : 0);
    sb_printf(&sb, "阈值：清理 %d / 归档 %d token\n",
              (int)(上限 * s->cfg->clean_at), (int)(上限 * s->cfg->archive_at));
    sb_printf(&sb, "折卷：到第 %d 条（折卡 %zu 字，阈值 %d token）\n", s->折到,
              s->折卡 ? strlen(s->折卡) : (size_t)0, s->cfg->fold_tokens);

    char 目录[MAX_PATH_LEN];
    snprintf(目录, sizeof(目录), "%s/05-交接/上下文", s->cfg->workspace);
    char **names = NULL;
    int n = 0;
    if (list_dir(目录, &names, &n) == 0) {
        sb_printf(&sb, "已压缩区间：%d 个\n", n);
        for (int i = 0; i < n && i < 20; i++)
            sb_printf(&sb, "  · 05-交接/上下文/%s\n", names[i]);
        free_list(names, n);
    } else {
        sb_append(&sb, "还没有压缩区间\n");
    }

    sb_append(&sb, "工具：action=search keyword=… / action=decompress id=… / "
                   "action=compress keep_recent=…\n");
    return sb_take(&sb);
}

/* ============================================================
 * 交接
 * ============================================================ */

/* 去掉模型习惯加的 ``` 围栏，只留正文 */
static char *去围栏(const char *s) {
    const char *p = s ? s : "";
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;

    if (!strncmp(p, "```", 3)) {
        const char *nl = strchr(p, '\n');
        if (nl) p = nl + 1;
    }
    char *out = str_dup(p);
    str_trim_inplace(out);

    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) n--;
    if (n >= 3 && !strncmp(out + n - 3, "```", 3)) {
        n -= 3;
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) n--;
        out[n] = '\0';
    }
    return out;
}

/*
 * 更新交接文档（8.2 重写）
 *
 * 旧版让模型调「写文件」工具，内核只执行、不检查：
 * 工具参数被截断或模型漏写 content 时，会静默写出 0 字节，
 * 还白烧一次完整请求。
 *
 * 现在改成：把交接正文当普通回复拿回来，由内核自己落盘并校验；
 * 少于 20 字或写后读回为空，都算失败，保留旧文件并提示，不写空文件。
 */
int handoff_update(Session *s) {
    if (!s || !cJSON_IsArray(s->messages)) return 0;

    /* 交接请求也带着完整历史；先补好断口，否则这次请求自己就 400 */
    if (修历史(s)) 存盘(s);

    char *旧 = memory_read_full_handoff(s->cfg);
    if (!旧) {
        if (s->cb.on_text) s->cb.on_text("系统", "交接更新失败：无法读取完整旧稿", s->cb.ud);
        return 0;
    }

    /*
     * 字数上限必须和 HANDOFF_MAX_BYTES 挂钩，不能写死。
     *
     * 老版本写死「4000 字以内」，而 4000 个汉字约等于 12000 字节，
     * 正好等于读取时的默认截断上限。模型照着提示写满就必然越界，
     * 超出部分在注入上下文时被静默丢掉 —— 提示和限制互相打架。
     *
     * 现在按配置反推：字节上限 × 80% 安全余量 ÷ 3（UTF-8 中文约 3 字节）。
     * 留 20% 是给 markdown 表格、英文路径（1 字节）之外的余量，
     * 实际中文占比一般 80%~90%，够用。
     */
    size_t 字节上限 = (s->cfg->handoff_max_bytes > 0)
                      ? (size_t)s->cfg->handoff_max_bytes : 12000;
    size_t 可写字数 = 字节上限 * 8 / 10 / 3;
    if (可写字数 < 500) 可写字数 = 500;          /* 太小就没法写了 */

    StrBuf pb;
    sb_init(&pb);
    sb_append(&pb,
        "现在更新交接文档。请直接输出 AGENTS.md 的完整正文（markdown），"
        "不要调用工具，不要写解释，不要加代码围栏。\n\n"
        "必须包含这四节：\n"
        "- 当前在做什么\n- 最近完成\n- 下一步\n- 重要约定\n\n"
        "写具体事实、文件路径和未完成事项；只留下一个人真正需要知道的。\n");
    sb_printf(&pb,
        "**硬性长度限制：全文不超过 %zu 字节（约 %zu 个汉字）。**"
        "超过这个长度的部分会被直接截掉，等于白写，"
        "而且会让接手的人看不到结尾的关键约定。\n",
        字节上限 * 8 / 10, 可写字数);
    sb_append(&pb,
        "现有内容里已经过时、重复、或者不再需要的，果断删掉再写新的 —— "
        "这份文档的价值在于准确和短，不在于全。\n");
    if (*旧) {
        sb_append(&pb, "\n现有交接（保留仍有效的内容）：\n<<<\n");
        sb_append(&pb, 旧);
        sb_append(&pb, "\n>>>\n");
    }
    cJSON *req = cJSON_CreateArray();
    char *sysprompt = build_system_prompt(s->cfg, s);
    int ready = req && append_text_message(req, "system", sysprompt);
    free(sysprompt);
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, s->messages) {
        if (!ready) break;
        cJSON *d = cJSON_Duplicate(m, 1);
        ready = d && cJSON_AddItemToArray(req, d);
        if (!ready) cJSON_Delete(d);
    }
    ready = ready && append_text_message(req, "user", pb.data);
    sb_free(&pb);
    if (!ready) {
        cJSON_Delete(req);
        free(旧);
        return 0;
    }

    LLMResult r;
    int rc = llm_chat(s->cfg, req, NULL, NULL, NULL, NULL, &r);
    cJSON_Delete(req);
    写用量日志(s, &r);

    char *正文 = NULL;
    if (rc == 0 && r.content.len > 0) 正文 = 去围栏(r.content.data);
    llm_result_free(&r);

    if (!正文 || strlen(正文) < 20) {
        if (s->cb.on_text)
            s->cb.on_text("系统", "交接更新失败：模型没有返回可用正文，旧文件保留", s->cb.ud);
        free(正文);
        free(旧);
        return 0;
    }

    int ok = memory_replace_handoff(s->cfg, 旧, 正文) == 0;
    if (ok) {
        /*
         * 写入不做截断 —— 拦下来只会让文档卡在旧版本，更糟。
         * 但必须明确告诉用户：超出的那部分，下次注入上下文时是看不到的。
         * 老版本这里只说「已更新（N 字）」，超没超只有自己知道。
         */
        size_t 实际 = strlen(正文);
        size_t 上限 = (s->cfg->handoff_max_bytes > 0)
                      ? (size_t)s->cfg->handoff_max_bytes : 12000;
        char buf[256];
        if (实际 > 上限) {
            snprintf(buf, sizeof(buf),
                     "交接已更新（%zu 字节）⚠ 超出上限 %zu 字节，"
                     "尾部约 %zu 字节不会进上下文，下次请压缩",
                     strlen(正文), 上限, 实际 - 上限);
        } else if (实际 * 10 >= 上限 * 8) {
            /* 到 80% 就开始提醒，别等真超了才说 */
            snprintf(buf, sizeof(buf),
                     "交接已更新（%zu 字节）· 已用 %zu%%，接近上限 %zu",
                     strlen(正文), 实际 * 100 / 上限, 上限);
        } else {
            snprintf(buf, sizeof(buf), "交接已更新（%zu 字节）", strlen(正文));
        }
        if (s->cb.on_text) s->cb.on_text("系统", buf, s->cb.ud);
    } else {
        if (s->cb.on_text)
            s->cb.on_text("系统", "交接写入失败或内容为空，旧文件保留", s->cb.ud);
    }

    free(正文);
    free(旧);
    return ok;
}

/* ============================================================
 * 发一条消息（主循环）
 * ============================================================ */

void 通知(Session *s, const char *who, const char *text) {
    if (s->cb.on_text) s->cb.on_text(who, text, s->cb.ud);
}

/* llm 的回调是 (片段, 用户数据)，这里转给界面，用户数据改回 session */
void 转发思考(const char *frag, void *ud) {
    Session *s = ud;
    if (s->cb.on_thinking) s->cb.on_thinking(frag, s->cb.ud);
}

/*
 * 修历史：确保每条带 tool_calls 的 assistant 消息后面，
 * 每个调用都有对应的 tool 结果；孤立的 tool 消息删掉。
 *
 * 服务端对“工具批次不完整”是硬报错的（400 interrupts a tool batch），
 * 一旦历史里留下这种断口，之后每条请求都会失败。这里在发送前自愈。
 */
int 修历史(Session *s) { return 修历史检查(s, NULL); }

static int 修历史检查(Session *s, int *ok) {
    if (ok) *ok = 1;
    if (!s || !cJSON_IsArray(s->messages)) return 0;
    int 修过 = 0;

    /* 第一遍：删掉没有对应 assistant 调用的孤立 tool 消息 */
    for (int i = 0; i < cJSON_GetArraySize(s->messages); i++) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *role = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(role) || strcmp(role->valuestring, "tool")) continue;

        cJSON *id = cJSON_GetObjectItem(m, "tool_call_id");
        int 有主 = 0;

        for (int k = i - 1; k >= 0; k--) {
            cJSON *pm = cJSON_GetArrayItem(s->messages, k);
            cJSON *pr = cJSON_GetObjectItem(pm, "role");
            if (!cJSON_IsString(pr)) break;
            if (!strcmp(pr->valuestring, "tool")) continue;

            cJSON *tcs = cJSON_GetObjectItem(pm, "tool_calls");
            if (cJSON_IsArray(tcs)) {
                cJSON *tc = NULL;
                cJSON_ArrayForEach(tc, tcs) {
                    cJSON *tid = cJSON_GetObjectItem(tc, "id");
                    if (cJSON_IsString(tid) && cJSON_IsString(id) &&
                        !strcmp(tid->valuestring, id->valuestring)) { 有主 = 1; break; }
                }
            }
            break;
        }

        if (!有主) {
            cJSON_DeleteItemFromArray(s->messages, i);
            修过 = 1;
            i--;
        }
    }

    /* 第二遍：每个 tool_call 都要有对应结果，缺的补占位 */
    for (int i = 0; i < cJSON_GetArraySize(s->messages); i++) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *role = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(role) || strcmp(role->valuestring, "assistant")) continue;

        cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
        if (!cJSON_IsArray(tcs) || cJSON_GetArraySize(tcs) == 0) continue;

        /* 本批 tool 结果已经覆盖到哪，以及已有的 id */
        int 批尾 = i + 1;
        while (批尾 < cJSON_GetArraySize(s->messages)) {
            cJSON *nm = cJSON_GetArrayItem(s->messages, 批尾);
            cJSON *nr = cJSON_GetObjectItem(nm, "role");
            if (!cJSON_IsString(nr) || strcmp(nr->valuestring, "tool")) break;
            批尾++;
        }

        int 插在 = 批尾;
        cJSON *tc = NULL;
        cJSON_ArrayForEach(tc, tcs) {
            cJSON *tid = cJSON_GetObjectItem(tc, "id");
            const char *want = cJSON_IsString(tid) ? tid->valuestring : "call_0";

            int 有 = 0;
            for (int k = i + 1; k < 批尾; k++) {
                cJSON *nm = cJSON_GetArrayItem(s->messages, k);
                cJSON *nid = cJSON_GetObjectItem(nm, "tool_call_id");
                if (cJSON_IsString(nid) && !strcmp(nid->valuestring, want)) { 有 = 1; break; }
            }
            (void)有;
            break;   /* 只探一次，下面统一处理 */
        }

        /* 逐个核对，缺的插到批尾 */
        cJSON_ArrayForEach(tc, tcs) {
            cJSON *tid = cJSON_GetObjectItem(tc, "id");
            const char *want = cJSON_IsString(tid) ? tid->valuestring : "call_0";

            int 有 = 0;
            for (int k = i + 1; k < 批尾; k++) {
                cJSON *nm = cJSON_GetArrayItem(s->messages, k);
                cJSON *nid = cJSON_GetObjectItem(nm, "tool_call_id");
                if (cJSON_IsString(nid) && !strcmp(nid->valuestring, want)) { 有 = 1; break; }
            }
            if (有) continue;

            cJSON *tm = 新历史消息("tool");
            if (!cJSON_GetObjectItem(tm, "role") || !cJSON_GetObjectItem(tm, MXY_MESSAGE_TIMESTAMP) ||
                !cJSON_AddStringToObject(tm, "tool_call_id", want) ||
                !cJSON_AddStringToObject(tm, "content", "（这条结果在历史里缺失，已补占位）") ||
                !cJSON_InsertItemInArray(s->messages, 插在, tm)) {
                cJSON_Delete(tm);
                if (ok) *ok = 0;
                return 修过;
            }
            批尾++;
            插在++;
            修过 = 1;
        }
        i = 批尾 - 1;
    }

    return 修过;
}

int session_repair(Session *s) { return 修历史(s); }

/* 每轮输入预算：优先用绝对 token 预算，0 则退回 CONTEXT_K */
int 预算tokens(const Config *c) {
    return compress_input_budget(c);
}

/*
 * 大工具输出落盘：原文写进 03-临时/工具原文/，模型只拿头尾 + 路径。
 * 想省钱又不丢细节，这一招最有效——需要时模型自己「读文件」。
 */
char *落盘大输出(Session *s, const char *name, char *result) {
    int 门槛 = s->cfg->spill_chars;
    /* 9.1.6：读文件不再单独抬门槛，SPILL_CHARS 说了算（跟 MAX_TOOL_OUTPUT 一样） */
    (void)name;
    if (!result || !门槛 || (int)strlen(result) <= 门槛)
        return result;

    /*
     * 8.4.35 修：头尾留多少按门槛算，并且「变不短就不落盘」。
     * 旧逻辑门槛很小时（比如 1200 字），头留 600 + 尾留 600 + 提示语，
     * 落盘后反而比原文长，白写一个文件还多花钱。
     */
    size_t 总 = strlen(result);
    size_t 头len = utf8_safe_len(result, (size_t)(门槛 / 2));
    size_t 尾len = (size_t)(门槛 / 8);
    if (尾len > 总 - 头len) 尾len = 0;
    if (头len + 尾len + 160 >= 总) return result;

    char dir[MAX_PATH_LEN];
    snprintf(dir, sizeof(dir), "%s/03-临时/工具原文", s->cfg->workspace);
    mkdir_p(dir);

    static int 序号 = 0;
    char ts[32];
    time_now_compact(ts, sizeof(ts));
    char fname[128];
    snprintf(fname, sizeof(fname), "%s-%03d.txt", ts, ++序号);
    char *full = path_join(dir, fname);

    StrBuf doc;
    sb_init(&doc);
    sb_printf(&doc, "# 工具原文：%s\n\n%s\n", name ? name : "", result);
    int 写好 = (write_file(full, doc.data ? doc.data : "") == 0);
    sb_free(&doc);

    if (!写好) { free(full); return result; }

    const char *尾 = result + 总 - 尾len;
    while (((unsigned char)*尾 & 0xC0) == 0x80) 尾++;
    size_t 省 = 总 - 头len - strlen(尾);

    StrBuf out;
    sb_init(&out);
    sb_append_len(&out, result, 头len);
    sb_printf(&out, "\n\n…（中间 %zu 字符已省略，完整原文在 03-临时/工具原文/%s，需要时用「读文件」查看）\n\n",
              省, fname);
    sb_append(&out, 尾);

    free(result);
    free(full);
    return sb_take(&out);
}

/*
 * 落盘原文的过期清理。
 *
 * 03-临时/工具原文/ 和 03-临时/回复原文/ 只增不减：一个长会话下来上千个文件、
 * 十来兆，越攒越多也不影响功能，但总有一天会把工作区的空间吃掉。
 * 规则：按修改时间留最新的 keep 个，其余删掉 —— 会话里可能还在引用它们，
 * 所以只在开新会话时清，且保底留 keep 个。
 */
void 清落盘原文(const Config *cfg, const char *rel, int keep) {
    if (keep < 1) return;
    char 目录[MAX_PATH_LEN];
    snprintf(目录, sizeof(目录), "%s/%s", cfg->workspace, rel);
    char **names = NULL;
    int n = 0;
    if (list_dir(目录, &names, &n) != 0 || n <= keep) return;

    struct 落盘项 { char 名[128]; long 时间; };
    struct 落盘项 *项 = calloc((size_t)n, sizeof(*项));
    if (!项) { free_list(names, n); return; }

    int 收 = 0;
    for (int i = 0; i < n; i++) {
        char 全[MAX_PATH_LEN * 2];
        if (snprintf(全, sizeof(全), "%s/%s", 目录, names[i]) >= (int)sizeof(全)) continue;
        struct stat st;
        if (stat(全, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(项[收].名, sizeof(项[收].名), "%s", names[i]);
        项[收].时间 = (long)st.st_mtime;
        收++;
    }
    free_list(names, n);

    for (int i = 0; i < 收; i++)
        for (int j = i + 1; j < 收; j++)
            if (项[j].时间 < 项[i].时间) { struct 落盘项 t = 项[i]; 项[i] = 项[j]; 项[j] = t; }

    for (int i = 0; i < 收 - keep; i++) {
        char 全[MAX_PATH_LEN * 2];
        if (snprintf(全, sizeof(全), "%s/%s", 目录, 项[i].名) >= (int)sizeof(全)) continue;
        unlink(全);
    }
    free(项);
}

/*
 * 我的长回复落盘：结论留上下文，推导过程进文件。
 *
 * 为什么需要：工具输出早有 SPILL_CHARS 兜着，但 assistant 回复一直是原样进历史。
 * 实测一个长会话里，我自己的话占 41~66% 的体积，比工具输出还多。
 * 压缩时这些内容压不动（都在「最近 N 轮」保留区里），
 * 于是压缩只能砍掉 1~2%，却要付一次缓存重建的钱 —— 纯亏。
 *
 * 现在的做法：超过 REPLY_SPILL_CHARS 就写全文到 03-临时/回复原文/，
 * 历史里留开头一段（结论通常在最前面）+ 文件路径，需要细节时自己读回来。
 */
char *落盘回复(Session *s, const char *content) {
    if (!content) return NULL;
    int 门槛 = s->cfg->reply_spill_chars;
    if (门槛 <= 0 || (int)strlen(content) <= 门槛) return str_dup(content);

    char dir[MAX_PATH_LEN];
    snprintf(dir, sizeof(dir), "%s/03-临时/回复原文", s->cfg->workspace);
    mkdir_p(dir);

    static int 序号 = 0;
    char ts[32];
    time_now_compact(ts, sizeof(ts));
    char fname[128];
    snprintf(fname, sizeof(fname), "%s-%03d.md", ts, ++序号);
    char *full = path_join(dir, fname);

    StrBuf doc;
    sb_init(&doc);
    sb_printf(&doc, "# 回复原文 %s\n\n%s\n", ts, content);
    int 写好 = (write_file(full, doc.data ? doc.data : "") == 0);
    sb_free(&doc);

    if (!写好) { free(full); return str_dup(content); }

    /*
     * 留多少头？结论一般在前两三千字内，取门槛的 3/4，
     * 剩余空间留给提示语，保证落盘后的消息一定比原文短。
     */
    size_t 总 = strlen(content);
    size_t 头len = utf8_safe_len(content, (size_t)(门槛 * 3 / 4));
    if (头len > 总) 头len = 总;

    StrBuf out;
    sb_init(&out);
    sb_append_len(&out, content, 头len);
    sb_printf(&out, "\n\n…（全文 %zu 字符，中间 %zu 字符已省略。"
                    "完整内容在 03-临时/回复原文/%s，需要时用「读文件」查看）",
              总, 总 - 头len, fname);

    /* 落盘后必须真的更短，否则白写一个文件 */
    if (out.len >= 总) {
        sb_free(&out);
        free(full);
        return str_dup(content);
    }

    free(full);
    return sb_take(&out);
}

/*
 * 工具调用参数落盘（8.4.35）
 *
 * 为什么需要：一个长会话里，我自己写的命令和 Python 代码（tool_calls 的
 * arguments）实测能占到历史体积的 37%——比工具输出还多。这些代码执行完
 * 就再也没用过，但每轮请求都原样重发。
 *
 * 跟落盘回复同一个思路：超门槛就写进 03-临时/参数原文/，历史里留开头 +
 * 文件路径。开头留下是因为失败重试时往往还要看原来的命令长什么样。
 *
 * 返回新字符串（调用方负责 free），不需要落盘时返回 NULL。
 */
char *落盘参数(Session *s, const char *args) {
    if (!args) return NULL;
    int 门槛 = s->cfg->args_spill_chars;
    if (门槛 <= 0 || (int)strlen(args) <= 门槛) return NULL;

    size_t 总 = strlen(args);
    size_t 头len = utf8_safe_len(args, (size_t)(门槛 / 3));
    if (头len + 200 >= 总) return NULL;

    char dir[MAX_PATH_LEN];
    snprintf(dir, sizeof(dir), "%s/03-临时/参数原文", s->cfg->workspace);
    mkdir_p(dir);

    static int 序号 = 0;
    char ts[32];
    time_now_compact(ts, sizeof(ts));
    char fname[128];
    snprintf(fname, sizeof(fname), "%s-%03d.txt", ts, ++序号);
    char *full = path_join(dir, fname);

    /*
     * 写文件时把 JSON 转义解开：arguments 是 JSON 字符串，
     * 里面 \n 是字面两字符。原样写进文件的话，读文件看到的是
     * 挤成一行的转义文本，没法看。解一层后就是原始代码。
     */
    /* 8.4.43：改存格式化 JSON，还原时一步 cJSON_Parse 就行。
      旧格式是 "## key\n\n值" 笔记，参数里只要出现 "\n\n## "
      就会切错→还原失败→工具被跳过。 */
    cJSON *解 = cJSON_Parse(args);
    char *存 = 解 ? cJSON_Print(解) : NULL;
    if (!存) 存 = str_dup(args);
    int 写好 = (write_file(full, 存 ? 存 : "") == 0);
    free(存);
    if (解) cJSON_Delete(解);
    free(full);

    if (!写好) return NULL;

    /*
     * 必须仍然是合法 JSON：服务端会校验 tool_calls 的 arguments，
     * 塞一段截断的代码会直接 400，整个会话就废了。
     * 所以改成压缩过的 JSON 对象——开头留一段，其余用路径替代。
     */
    /* 8.4.42：占位只留一个键，不再带原文片段。
     * 带片段时模型会把片段当成自己已写过的参数接着补，连旧文件名一起照抄。
     */
    StrBuf out;
    sb_init(&out);
    sb_printf(&out, "{\"_落盘省略\":\"参数共 %zu 字符，原文已存在 03-临时/参数原文/%s，"
                    "这只是占位不是真实参数，别照抄；要用就重新完整发送。\"}",
               总, fname);
    return sb_take(&out);
}

/* ============================================================
 * 落盘参数占位还原（8.4.40）
 *
 * 参数超长时 落盘参数() 会把历史里的 arguments 换成
 *   {"_落盘省略":"…参数原文/文件名…"}
 * （8.4.41 及以前是 {"_原文":…,"_开头":…,"_省略":…}，两种都认）
 * 下一轮模型会把这个形状当真实参数照抄，tool_validate 就失败。
 * 这里按文件名读回原文，按 "## key\n\n值" 的格式拆回 JSON。
 * 认不出来或读不到就返回 NULL，调用方走原来的失败分支。
 * ============================================================ */

int 像占位参数(const char *argstr) {
    if (!argstr || *argstr != '{') return 0;
    if (!strstr(argstr, "_落盘省略") && !strstr(argstr, "_省略") &&
        !strstr(argstr, "_开头"))
        return 0;
    return 1;
}

/* 从占位 JSON 里取文件名：优先 _原文，否则从 _省略 的中文里抠 */
static char *占位文件名(const char *argstr) {
    cJSON *o = cJSON_Parse(argstr);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return NULL;
    }
    char *ret = NULL;
    const char *v = arg_str(o, "_原文", NULL);
    if (v && *v) ret = str_dup(v);
    if (!ret) {
        const char *w = arg_str(o, "_落盘省略", NULL);
        if (w && *w) {
            const char *q = strstr(w, "参数原文/");
            if (q) {
                q += strlen("参数原文/");
                size_t m = 0;
                while (q[m] && m < 200 && q[m] != '.' ) m++;
                if (m >= 15 && m < 200) {
                    size_t ext = 0;
                    while (q[m + ext] && ext < 8 &&
                           (isalnum((unsigned char)q[m + ext]) || q[m + ext] == '.'))
                        ext++;
                    ret = str_dup_n(q, m + ext);
                }
            }
        }
    }
    if (!ret) {
        const char *s = arg_str(o, "_省略", NULL);
        const char *p = s ? strstr(s, "参数原文/") : NULL;
        if (p) {
            p += strlen("参数原文/");
            size_t n = 0;
            while (p[n] && n < 200 && p[n] != ',' && p[n] != '\xef' &&
                   p[n] != ' ' && p[n] != '\n')
                n++;
            if (n) ret = str_dup_n(p, n);
        }
    }
    cJSON_Delete(o);
    if (!ret || !*ret) {
        free(ret);
        return NULL;
    }
    /* 只接受纯文件名：不许带目录、不许 ..、只允许字母数字 - _ . */
    if (strchr(ret, '/') || strchr(ret, '\\') || strstr(ret, "..")) {
        free(ret);
        return NULL;
    }
    for (const char *q = ret; *q; q++) {
        unsigned char c = (unsigned char)*q;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.')) {
            free(ret);
            return NULL;
        }
    }
    return ret;
}

/* 取工具的 properties（副本，调用方负责 cJSON_Delete）；拿不到返回 NULL */
static cJSON *取属性schema(const char *name) {
    const Tool *t = tool_find(name);
    if (!t || !t->params_json || !*t->params_json) return NULL;
    cJSON *spec = cJSON_Parse(t->params_json);
    if (!cJSON_IsObject(spec)) {
        cJSON_Delete(spec);
        return NULL;
    }
    cJSON *props = cJSON_GetObjectItemCaseSensitive(spec, "properties");
    cJSON *copy = cJSON_IsObject(props) ? cJSON_Duplicate(props, 1) : NULL;
    cJSON_Delete(spec);
    return copy;
}

static int 是已知键(cJSON *props, const char *k, size_t n) {
    if (!props) return 1;   /* 没有 schema 就宽松，切在像 key 的行上 */
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, props) {
        /* 遍历的是 properties 的子项，键名在 it->string 上 */
        if (it->string && strlen(it->string) == n && !strncmp(it->string, k, n))
            return 1;
    }
    return 0;
}

static void 填一项(cJSON *out, const char *key, size_t klen, const char *v, size_t vlen,
                   cJSON *props) {
    char kbuf[128];
    if (klen == 0 || klen >= sizeof(kbuf)) return;
    memcpy(kbuf, key, klen);
    kbuf[klen] = '\0';

    const char *type = NULL;
    if (props) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(props, kbuf);
        cJSON *t = p ? cJSON_GetObjectItemCaseSensitive(p, "type") : NULL;
        if (cJSON_IsString(t)) type = t->valuestring;
    }
    int 按原类型 = 0;
    if (type) 按原类型 = strcmp(type, "string") != 0;
    else if (vlen && (v[0] == '{' || v[0] == '[')) 按原类型 = 1;

    char *vs = str_dup_n(v, vlen);
    if (!vs) return;
    if (按原类型) {
        cJSON *parsed = cJSON_Parse(vs);
        if (parsed) {
            cJSON_AddItemToObject(out, kbuf, parsed);
            free(vs);
            return;
        }
    }
    cJSON_AddStringToObject(out, kbuf, vs);
    free(vs);
}

/* 读回原文，重建参数对象；失败返回 NULL */
static cJSON *还原落盘参数(Session *s, const char *name, const char *argstr) {
    if (!s || !s->cfg || !像占位参数(argstr)) return NULL;
    char *fn = 占位文件名(argstr);
    if (!fn) return NULL;

    char rel[MAX_PATH_LEN];
    snprintf(rel, sizeof(rel), "03-临时/参数原文/%s", fn);
    free(fn);
    char *full = path_join(s->cfg->workspace, rel);
    if (!full) return NULL;
    size_t 长 = 0;
    char *txt = read_file(full, &长);
    free(full);
    if (!txt) return NULL;
    if (长 == 0) {
        free(txt);
        return NULL;
    }

    /* 8.4.43：新格式就是一份格式化 JSON，一步读回。
      读不成才回退旧的 "## key" 笔记格式（历史文件还在）。 */
    {
        cJSON *新 = cJSON_Parse(txt);
        if (cJSON_IsObject(新) && cJSON_GetArraySize(新) > 0) {
            free(txt);
            return 新;
        }
        if (新) cJSON_Delete(新);
    }

    cJSON *props = 取属性schema(name);
    cJSON *out = cJSON_CreateObject();
    const char *end = txt + 长;

    /* 找所有 "\n\n## key\n" 切点。切点位置 cst[i]，值起点 vst[i] */
    const char *cst[64], *vst[64], *kst[64];
    size_t kln[64];
    int n = 0;
    const char *scan = txt;
    while (n < 64 && (scan = strstr(scan, "\n\n## ")) != NULL) {
        const char *ks = scan + 5;
        const char *ke = strchr(ks, '\n');
        if (!ke) break;
        size_t klen = (size_t)(ke - ks);
        if (!是已知键(props, ks, klen)) {
            scan = ks;
            continue;
        }
        const char *vs = ke + 1;
        while (vs < end && *vs == '\n') vs++;
        cst[n] = scan;
        kst[n] = ks;
        kln[n] = klen;
        vst[n] = vs;
        n++;
        scan = ke;
    }

    for (int i = 0; i < n; i++) {
        const char *vend = (i + 1 < n) ? cst[i + 1] : end;
        size_t vlen = (size_t)(vend - vst[i]);
        while (vlen && vst[i][vlen - 1] == '\n') vlen--;
        填一项(out, kst[i], kln[i], vst[i], vlen, props);
    }
    if (props) cJSON_Delete(props);

    if (n == 0 || !cJSON_GetArraySize(out)) {
        cJSON_Delete(out);
        free(txt);
        return NULL;
    }
    free(txt);
    return out;
}

/* 就地替换一次调用的参数；认不出来什么都不做 */
void 还原占位(Session *s, ToolCall *c) {
    if (!s || !c || !c->arguments.data) return;
    cJSON *fix = 还原落盘参数(s, c->name, c->arguments.data);
    if (!fix) return;
    char *js = cJSON_PrintUnformatted(fix);
    if (!js) {
        cJSON_Delete(fix);
        return;
    }
    cJSON_Delete(c->args);
    c->args = fix;
    sb_clear(&c->arguments);
    sb_append(&c->arguments, js);
    cJSON_free(js);
    log_debug("落盘参数已还原：%s", c->name ? c->name : "?");
}

/* 每加一条消息就落盘一次：聊一半退出也不丢 */
int 存盘(Session *s) {
    int rc = session_save(s);
    if (rc && s) s->保存待重试 = 1;
    if (rc && s && s->cb.on_text)
        s->cb.on_text("系统", "会话保存失败，本次修改仍在内存中", s->cb.ud);
    return rc;
}

static int 插入插话(Session *s, char *文字);

/* 一次取走全部排队插话，按行合并成一条，减少轮次和费用。 */
static char *取全部插话(Session *s, int *条数) {
    if (条数) *条数 = 0;
    if (!s->cb.take_interjection) return NULL;
    StrBuf sb;
    sb_init(&sb);
    int n = 0;
    for (;;) {
        char *one = s->cb.take_interjection(s->cb.ud);
        if (!one) break;
        if (*one) {
            if (n) sb_append(&sb, "\n");
            sb_append(&sb, one);
            n++;
        }
        free(one);
    }
    if (条数) *条数 = n;
    if (!n) { sb_free(&sb); return NULL; }
    return sb_take(&sb);
}

/* 8.4.43：返回真正合并进去的条数。
   以前返回 void，调用处只能拿“失败”当“有插话”用，结果插话写进历史却不继续问模型。 */
int 合并插话(Session *s, int *失败) {
    int n = 0;
    char *合 = 取全部插话(s, &n);
    if (!合) return 0;
    if (n > 1) {
        char buf[128];
        snprintf(buf, sizeof(buf), "已合并 %d 条插话，正在发送", n);
        通知(s, "系统", buf);
    }
    if (插入插话(s, 合) && 失败) *失败 = 1;
    return n;
}

static int 插入插话(Session *s, char *文字) {
    if (!文字 || !*文字) { free(文字); return 0; }
    cJSON *um = 新历史消息("user");
    cJSON_AddStringToObject(um, "content", 文字);
    cJSON_AddItemToArray(s->messages, um);
    s->已用轮数++;
    int rc = 存盘(s);
    if (!rc && s->cb.on_text) s->cb.on_text("系统", "插话已插入，继续处理", s->cb.ud);
    free(文字);
    return rc;
}

/*
 * 自动起标题：直接取第一条用户消息压成一行，不发额外请求。
 * 旧版会另发一次小请求（不带主提示词），插在主请求之间把前缀缓存打掉。
 */
void 生成标题(Session *s) {
    if (!s || s->标题已生成) return;

    cJSON *m0 = NULL;
    cJSON_ArrayForEach(m0, s->messages) {
        cJSON *r0 = cJSON_GetObjectItem(m0, "role");
        if (!cJSON_IsString(r0) || strcmp(r0->valuestring, "user")) continue;

        char *文 = message_text(m0);
        if (!文) continue;
        char *t = str_trim_inplace(文);
        if (*t && strncmp(t, "[上一轮的交接记录", strlen("[上一轮的交接记录")) != 0) {
            char *q = utf8_truncate_dup(t, 40);
            if (q && *q) {
                snprintf(s->title, sizeof(s->title), "%s", q);
                s->标题已生成 = 1;
            }
            free(q);
        }
        free(文);
        if (s->标题已生成) return;
    }
}

/* 图只在收到它的那一轮真发给模型：一轮结束后永久折成带路径的文字占位（见 折叠全部图）。
 * 不设体积上限、不按轮数重算，也不把 base64 留在会话文件里。 */
#define 请求图片上限 10           /* 单条消息最多带几张图 */

/* 一个内容数组里有几张图 */
static int 数图片片段(const cJSON *parts) {
    int n = 0;
    if (!cJSON_IsArray(parts)) return 0;
    cJSON *part = NULL;
    cJSON_ArrayForEach(part, (cJSON *)parts) {
        cJSON *type = cJSON_GetObjectItemCaseSensitive(part, "type");
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "image_url")) n++;
    }
    return n;
}

/* 一条消息里有几张图 */
/* 把一条消息里的图片永久折成带路径的文字占位（原地替换，base64 从内存和会话文件里一起消失）。
 * 附图时紧跟 image part 插了「（图：<路径>）」，这里把路径并进占位，以后还能用「看图」重开。
 * 返回折掉的图片张数。 */
static int 折叠消息图(cJSON *msg) {
    if (!msg) return 0;
    cJSON *content = cJSON_GetObjectItemCaseSensitive(msg, "content");
    if (!cJSON_IsArray(content) || 数图片片段(content) <= 0) return 0;
    cJSON *parts = cJSON_CreateArray();
    if (!parts) return 0;
    int 折了 = 0, 跳过路径 = 0;
    cJSON *part = NULL;
    cJSON_ArrayForEach(part, content) {
        cJSON *type = cJSON_GetObjectItemCaseSensitive(part, "type");
        int 是图 = cJSON_IsString(type) && !strcmp(type->valuestring, "image_url");
        if (跳过路径) {
            cJSON *t = cJSON_GetObjectItemCaseSensitive(part, "text");
            跳过路径 = 0;
            if (cJSON_IsString(type) && !strcmp(type->valuestring, "text") &&
                cJSON_IsString(t) && t->valuestring && str_starts(t->valuestring, "（图："))
                continue;      /* 路径已经印进占位里了，这一条不用留 */
        }
        if (是图) {
            char 占位[1200];
            const char *路径 = NULL;
            cJSON *nx = part->next;
            cJSON *nt = nx ? cJSON_GetObjectItemCaseSensitive(nx, "type") : NULL;
            cJSON *ntext = nx ? cJSON_GetObjectItemCaseSensitive(nx, "text") : NULL;
            if (cJSON_IsString(nt) && !strcmp(nt->valuestring, "text") &&
                cJSON_IsString(ntext) && ntext->valuestring &&
                str_starts(ntext->valuestring, "（图：")) {
                路径 = ntext->valuestring;
                跳过路径 = 1;
            }
            if (路径)
                snprintf(占位, sizeof(占位), "［图已看过%s—— 要看用「看图」工具重开］", 路径);
            else
                snprintf(占位, sizeof(占位), "［图已看过，需要时用「看图」工具重看原图］");
            cJSON *ph = cJSON_CreateObject();
            if (!ph || !cJSON_AddStringToObject(ph, "type", "text") ||
                !cJSON_AddStringToObject(ph, "text", 占位) ||
                !cJSON_AddItemToArray(parts, ph)) {
                cJSON_Delete(ph); cJSON_Delete(parts); return 0;
            }
            折了++;
        } else {
            cJSON *copy = cJSON_Duplicate(part, 1);
            if (!copy || !cJSON_AddItemToArray(parts, copy)) {
                cJSON_Delete(copy); cJSON_Delete(parts); return 0;
            }
        }
    }
    if (!折了) { cJSON_Delete(parts); return 0; }
    if (!cJSON_ReplaceItemInObjectCaseSensitive(msg, "content", parts)) {
        cJSON_Delete(parts); return 0;   /* 失败就保留原样，不能把内容丢了 */
    }
    return 折了;
}

/* 把历史里所有图片折成占位。返回改动过的消息条数。 */
int 折叠全部图(cJSON *messages) {
    if (!cJSON_IsArray(messages)) return 0;
    int 变了 = 0;
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, messages)
        if (折叠消息图(m) > 0) 变了++;
    return 变了;
}

/* 工具「看图」附上的图片拼成一条 user 消息接在工具结果后面：
 * tool 消息的 content 只能是字符串，图片塞不进 tool 消息。 */
void 挂工具图片(Session *s) {
    if (!s || !s->待发图片 || cJSON_GetArraySize(s->待发图片) <= 0) return;
    cJSON *um = 新历史消息("user");
    cJSON *parts = cJSON_CreateArray();
    cJSON *text = cJSON_CreateObject();
    int ok = um && parts && text && cJSON_AddStringToObject(text, "type", "text") &&
             cJSON_AddStringToObject(text, "text", "（以上是「看图」工具返回的图片）") &&
             cJSON_AddItemToArray(parts, text);
    while (ok && cJSON_GetArraySize(s->待发图片) > 0) {
        cJSON *part = cJSON_DetachItemFromArray(s->待发图片, 0);
        if (!part || !cJSON_AddItemToArray(parts, part)) { cJSON_Delete(part); ok = 0; break; }
    }
    if (!ok || !cJSON_AddItemToObject(um, "content", parts)) {
        if (!ok) cJSON_Delete(parts);
        cJSON_Delete(um);
        session_clear_images(s);
        return;
    }
    session_clear_images(s);
    cJSON_AddItemToArray(s->messages, um);
}

void 转发正文(const char *frag, void *ud) {
    Session *s = ud;
    if (s->cb.on_content) s->cb.on_content(frag, s->cb.ud);
}

/* 把 content（字符串或分片数组）还原成可读文本；图片只记一个占位。 */
char *message_text(const cJSON *message) {
    if (!cJSON_IsObject(message)) return str_dup("");
    cJSON *content = cJSON_GetObjectItemCaseSensitive(message, "content");
    if (cJSON_IsString(content)) return str_dup(content->valuestring ? content->valuestring : "");
    if (!cJSON_IsArray(content)) return str_dup("");
    StrBuf sb;
    sb_init(&sb);
    int 图 = 0;
    cJSON *part = NULL;
    cJSON_ArrayForEach(part, content) {
        cJSON *type = cJSON_GetObjectItemCaseSensitive(part, "type");
        cJSON *text = cJSON_GetObjectItemCaseSensitive(part, "text");
        if (cJSON_IsString(type) && !strcmp(type->valuestring, "image_url")) { 图++; continue; }
        if (cJSON_IsString(text) && text->valuestring) {
            if (sb.len) sb_append(&sb, "\n");
            sb_append(&sb, text->valuestring);
        }
    }
    if (图 && sb.len == 0) sb_append(&sb, "［图片］");
    return sb_take(&sb);
}

char *session_take_last_user(Session *s) {
    if (!s || !cJSON_IsArray(s->messages)) return NULL;
    int n = cJSON_GetArraySize(s->messages);
    int idx = -1;
    for (int i = n - 1; i >= 0; i--) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *r = cJSON_GetObjectItem(m, "role");
        if (cJSON_IsString(r) && !strcmp(r->valuestring, "user")) { idx = i; break; }
    }
    if (idx < 0) return NULL;

    char *text = message_text(cJSON_GetArrayItem(s->messages, idx));
    if (!text) return NULL;
    /* 当时附在前面的「[当前工程：…]」「[现在：…]」去掉，重发时内核会自己再加 */
    while (str_starts(text, "[当前工程：") || str_starts(text, "[现在：")) {
        char *nl = strchr(text, '\n');
        if (!nl) break;
        memmove(text, nl + 1, strlen(nl + 1) + 1);
    }
    {
        char *t2 = str_trim_inplace(text);
        if (t2 != text) memmove(text, t2, strlen(t2) + 1);
    }

    while (cJSON_GetArraySize(s->messages) > idx)
        cJSON_DeleteItemFromArray(s->messages, idx);
    if (s->折到 > idx) s->折到 = idx;
    if (s->已用轮数 > 0) s->已用轮数--;
    return text;
}

void session_clear_images(Session *s) {
    if (!s || !s->待发图片) return;
    cJSON_Delete(s->待发图片);
    s->待发图片 = NULL;
}

int session_pending_image_count(Session *s) {
    if (!s || !s->待发图片) return 0;
    return 数图片片段(s->待发图片);
}

static const char *图片类型(const unsigned char *p, size_t n) {
    if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
    if (n >= 3 && p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) return "image/jpeg";
    if (n >= 6 && !memcmp(p, "GIF8", 4)) return "image/gif";
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) return "image/webp";
    return NULL;
}

int session_attach_image(Session *s, const char *path, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!s || !path || !*path) {
        if (err) snprintf(err, errlen, "没有图片路径");
        return -1;
    }
    if (!s->cfg->vision) {
        if (err) snprintf(err, errlen, "配置里 VISION 是 off，改回 on 才能发图片");
        return -1;
    }
    if (s->待发图片 && 数图片片段(s->待发图片) >= 请求图片上限) {
        if (err) snprintf(err, errlen, "一条消息最多带 %d 张图片", 请求图片上限);
        return -1;
    }
    size_t len = 0;
    char *raw = read_file_limited(path, 6 * 1024 * 1024, &len, NULL);
    if (!raw) {
        if (err) snprintf(err, errlen, "读不到图片：%s", path);
        return -1;
    }
    const char *mime = 图片类型((const unsigned char *)raw, len);
    if (!mime) {
        free(raw);
        if (err) snprintf(err, errlen, "不支持这种图片格式（只认 PNG/JPEG/GIF/WebP）");
        return -1;
    }
    char *b64 = base64_encode((const unsigned char *)raw, len);
    free(raw);
    if (!b64) {
        if (err) snprintf(err, errlen, "图片编码失败（可能太大）");
        return -1;
    }
    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "data:%s;base64,%s", mime, b64);
    free(b64);
    if (!url.data) {
        if (err) snprintf(err, errlen, "内存不足");
        return -1;
    }
    cJSON *part = cJSON_CreateObject();
    cJSON *holder = cJSON_CreateObject();
    int ok = part && holder && cJSON_AddStringToObject(part, "type", "image_url") &&
             cJSON_AddStringToObject(holder, "url", url.data) &&
             cJSON_AddItemToObject(part, "image_url", holder);
    sb_free(&url);
    if (!ok) {
        cJSON_Delete(holder); cJSON_Delete(part);
        if (err) snprintf(err, errlen, "构造图片消息失败");
        return -1;
    }
    if (!s->待发图片 && !(s->待发图片 = cJSON_CreateArray())) {
        cJSON_Delete(part);
        if (err) snprintf(err, errlen, "内存不足");
        return -1;
    }
    /* 图后面紧跟一条路径文字：这一轮结束后 折叠全部图() 会把图和这条路径并成一条
     * 占位文字，模型以后还能凭路径用「看图」工具重开原图。 */
    char 标签文字[1200];
    snprintf(标签文字, sizeof(标签文字), "（图：%s）", path);
    cJSON *标签 = cJSON_CreateObject();
    int 标好 = 标签 && cJSON_AddStringToObject(标签, "type", "text") &&
               cJSON_AddStringToObject(标签, "text", 标签文字) &&
               cJSON_AddItemToArray(s->待发图片, part) &&
               cJSON_AddItemToArray(s->待发图片, 标签);
    if (!标好) {
        if (标签) cJSON_Delete(标签);
        cJSON_Delete(part);
        if (err) snprintf(err, errlen, "内存不足");
        return -1;
    }
    return 0;
}

/* 开场准备：钩子 / 修历史 / 重读配置 / 注入交接文档 / 加用户消息 / 存盘；返回 <0 表示中止本轮 */
int 开场准备(Session *s, const char *input) {
    /* 生命周期钩子 + 状态文件：外部脚本据此知道 AI 开始干活了 */
    g_本轮输入 = input;
    hooks_state(s, 1);
    hooks_run("turn_start", s, NULL, NULL, NULL, NULL);

    /* 历史里如果有“工具批次断口”，先补好，否则服务端会一直 400 */
    if (修历史(s)) {
        if (s->cb.on_text)
            s->cb.on_text("系统", "已修复历史里未完成的工具调用记录", s->cb.ud);
        存盘(s);
    }

    /* 重读配置（热更新） */
    int reload = config_reload_session(s->cfg);
    if (reload < 0) {
        const char *msg = reload == -2 ? "工作区已更改，本次保留当前会话和配置；请重新启动以切换工作区。" :
                                      "配置或危险命令清单重读失败，本轮继续使用上次有效配置。";
        if (s->cb.on_text) s->cb.on_text("系统", msg, s->cb.ud);
        else fprintf(stderr, "%s\n", msg);
    }
    s->上下文上限 = 预算tokens(s->cfg);

    /* 第一轮：把交接文档注入到历史（只一次，之后靠历史里的内容） */
    if (!s->交接已注入) {
        char *handoff = memory_read_handoff(s->cfg);
        if (handoff && *handoff) {
            StrBuf hb;
            sb_init(&hb);
            sb_append(&hb, "[上一轮的交接记录，供参考]\n\n");
            sb_append(&hb, handoff);
            cJSON *hm = 新历史消息("user");
            cJSON_AddStringToObject(hm, "content", hb.data ? hb.data : "");
            cJSON_AddItemToArray(s->messages, hm);
            sb_free(&hb);
        }
        free(handoff);
        s->交接已注入 = 1;
    }

    /* 加用户消息（当前工程附在前面，只影响本轮） */
    StrBuf ub;
    sb_init(&ub);
    if (s->当前工程[0]) {
        sb_printf(&ub, "[当前工程：%s]\n", s->当前工程);
    }
    {
        char *时 = time_now_short();
        sb_printf(&ub, "[现在：%s]\n", 时);
        free(时);
    }
    sb_append(&ub, input);

    cJSON *um = 新历史消息("user");
    int 带图 = s->待发图片 && cJSON_GetArraySize(s->待发图片) > 0;
    if (带图) {
        cJSON *parts = cJSON_CreateArray();
        cJSON *text = cJSON_CreateObject();
        int ok = parts && text && cJSON_AddStringToObject(text, "type", "text") &&
                 cJSON_AddStringToObject(text, "text", ub.data ? ub.data : input) &&
                 cJSON_AddItemToArray(parts, text);
        while (ok && cJSON_GetArraySize(s->待发图片) > 0) {
            cJSON *part = cJSON_DetachItemFromArray(s->待发图片, 0);
            if (!part || !cJSON_AddItemToArray(parts, part)) { cJSON_Delete(part); ok = 0; break; }
        }
        if (!ok) {
            cJSON_Delete(parts);
            通知(s, "系统", "图片消息构造失败，本次只发文字");
            带图 = 0;
        } else {
            cJSON_AddItemToObject(um, "content", parts);
        }
        session_clear_images(s);
    }
    if (!带图) cJSON_AddStringToObject(um, "content", ub.data ? ub.data : input);
    cJSON_AddItemToArray(s->messages, um);
    sb_free(&ub);
    s->已用轮数++;
    if (存盘(s)) return -1;       /* 保存成功后才发送付费请求。 */
    return 0;
}
