/*
 * guard.c —— 生命周期钩子与防注入（9.1.21 批 4-1 从 core.c 拆出）
 * hooks_run / hooks_poll / hooks_state 等钩子
 *   防注入闸 / 凭据路径判定 / 确认闸 tool_needs_confirm / 审计日志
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


/* ============================================================
 * 生命周期钩子 + 状态文件（8.4.19）
 *
 * 通知脚本以前只能靠 AI 自己记得去跑；现在内核在关键节点直接调钩子，
 * 跟 AI 记不记得无关。钩子全在 ~/.termux/hooks/<事件>.sh，
 * 不存在就静默跳过，出错也不影响主流程。
 * ============================================================ */

int g_hooks_enabled = 0;      /* 交互模式（或 MXY_HOOKS=1）打开，避免 mxy -p 套娃 */

#define 钩子最多并发 8


static 钩子运行 待收钩子[钩子最多并发];
static int      待收数 = 0;

/* 自动续：钩子退出码 99 表示「用一句话再跑一轮」。 */
static char 待续输入[4096];
static int  有待续输入 = 0;
static int  本轮已自动续 = 0;
const char *g_本轮输入 = NULL;   /* turn_start 时当前用户消息还没进历史 */

/* 只在 MXY_DEBUG=1 时写 ~/.mxy/hook.log；普通用户看不到内部细节也无所谓。 */
static void 钩子日志(const char *fmt, ...) {
    const char *on = getenv("MXY_DEBUG");
    if (!on || strcmp(on, "1") != 0) return;
    const char *h = 家目录();
    if (!h) return;

    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2];
    snprintf(dir, sizeof(dir), "%s/.mxy", h);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/hook.log", dir);

    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return;
    char 行[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(行, sizeof(行), fmt, ap);
    va_end(ap);
    char ts[64];
    time_now_str(ts, sizeof(ts));
    dprintf(fd, "%s %s\n", ts, 行);
    close(fd);
}

/* 把截断后的值放进环境；真的截断时明确标出来，别让钩子猜。 */
static void 设置截断变量(const char *名, const char *值, size_t 上限, const char *全文路径) {
    if (!值) return;
    char *短 = utf8_truncate_dup(值, 上限);
    if (!短) return;
    if (strlen(短) < strlen(值) && 全文路径 && *全文路径) {
        size_t 长度 = strlen(短) + strlen(全文路径) + 64;
        char *带标记 = malloc(长度);
        if (带标记) {
            snprintf(带标记, 长度, "%s\n[已截断，全文见 %s]", 短, 全文路径);
            setenv(名, 带标记, 1);
            free(带标记);
        }
    } else {
        setenv(名, 短, 1);
    }
    free(短);
}

/* 取本轮用户输入，作为 MXY_INPUT：优先用本轮参数，其次历史里最后一条。 */
static const char *最后用户输入(const Session *s) {
    if (g_本轮输入 && *g_本轮输入) return g_本轮输入;
    if (!s || !s->messages) return NULL;
    int n = cJSON_GetArraySize(s->messages);
    for (int i = n - 1; i >= 0; i--) {
        cJSON *m = cJSON_GetArrayItem(s->messages, i);
        cJSON *role = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(role) || strcmp(role->valuestring, "user") != 0) continue;
        cJSON *c = cJSON_GetObjectItem(m, "content");
        if (cJSON_IsString(c) && c->valuestring && *c->valuestring) return c->valuestring;
    }
    return NULL;
}

void hooks_path(const Config *cfg, char *out, size_t n, const char *事件) {
    out[0] = '\0';
    if (!事件 || !*事件) return;

    if (cfg && cfg->hooks_dir[0]) {
        char *目录 = path_expand_home(cfg->hooks_dir);
        if (目录 && *目录) snprintf(out, n, "%s/%s.sh", 目录, 事件);
        free(目录);
        return;
    }
    const char *h = 家目录();
    if (!h) return;
    snprintf(out, n, "%s/.termux/hooks/%s.sh", h, 事件);
}

/* 写 ~/.mxy/state：外部脚本据此判断忙闲，别撞车 */
void hooks_state(const Session *s, int busy) {
    const char *h = 家目录();
    if (!h) return;
    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2], tmp[MAX_PATH_LEN * 2 + 8];
    snprintf(dir, sizeof(dir), "%s/.mxy", h);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/state", dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "BUSY=%d\n", busy ? 1 : 0);
    if (s) {
        sb_printf(&sb, "SESSION=%s\n", s->sid);
        sb_printf(&sb, "TITLE=%s\n", s->title);
        sb_printf(&sb, "TURN=%d\n", s->已用轮数);
        sb_printf(&sb, "MODEL=%s\n", s->cfg->model);
    }
    sb_printf(&sb, "PID=%ld\n", (long)getpid());
    sb_printf(&sb, "UPDATED=%ld\n", (long)time(NULL));
    if (write_file(tmp, sb.data ? sb.data : "") == 0) rename(tmp, path);
    sb_free(&sb);
}

/* 钩子退出：记录、处理「99 = 自动续一轮」，并做限流。 */
static void 处理钩子退出(const 钩子运行 *r, int st) {
    if (WIFEXITED(st)) {
        int code = WEXITSTATUS(st);
        钩子日志("钩子 %s pid=%ld 退出码 %d", r->事件, (long)r->pid, code);
        if (code != 99) return;

        if (本轮已自动续) {
            钩子日志("钩子 %s 请求自动续，但本轮已续过，忽略", r->事件);
            return;
        }
        if (有待续输入) {
            /* 已经排队了，别叠第二条 */
            return;
        }

        char 文[4096] = "继续";
        const char *env = getenv("MXY_RETRY_TEXT");
        if (env && *env) snprintf(文, sizeof(文), "%s", env);

        /* 钩子可以把想说的话写进 ~/.mxy/retry.txt，优先于环境变量。 */
        const char *h = 家目录();
        if (h) {
            char path[MAX_PATH_LEN * 2];
            snprintf(path, sizeof(path), "%s/.mxy/retry.txt", h);
            char *内容 = read_file_limited(path, 4095, NULL, NULL);
            if (内容) {
                char *保存 = NULL;
                char *第一行 = strtok_r(内容, "\r\n", &保存);
                char *净 = 第一行 ? str_trim_inplace(第一行) : NULL;
                if (净 && *净) snprintf(文, sizeof(文), "%s", 净);
                free(内容);
            }
        }

        snprintf(待续输入, sizeof(待续输入), "%s", 文);
        有待续输入 = 1;
        本轮已自动续 = 1;
        钩子日志("钩子 %s 请求自动续：%s", r->事件, 待续输入);
    } else if (WIFSIGNALED(st)) {
        钩子日志("钩子 %s pid=%ld 被信号 %d 结束", r->事件, (long)r->pid, WTERMSIG(st));
    }
}

static void 移除钩子(int i) {
    待收钩子[i] = 待收钩子[待收数 - 1];
    待收数--;
}

/* 回收已退出的钩子；跑超时的杀整个进程组，内核永远不等坏钩子。 */
void hooks_poll(void) {
    if (待收数 == 0) return;
    double 现在 = time_now_epoch();
    for (int i = 0; i < 待收数; ) {
        钩子运行 *r = &待收钩子[i];
        int st = 0;
        pid_t w = waitpid(r->pid, &st, WNOHANG);
        if (w == r->pid) {
            处理钩子退出(r, st);
            移除钩子(i);
            continue;
        }
        if (w < 0 && errno == ECHILD) {   /* 已被别处回收 */
            移除钩子(i);
            continue;
        }
        if (r->超时毫秒 > 0 && (现在 - r->开始) * 1000.0 >= (double)r->超时毫秒) {
            钩子日志("钩子 %s pid=%ld 超时（%dms），强杀进程组", r->事件, (long)r->pid, r->超时毫秒);
            kill(-r->pid, SIGKILL);
            kill(r->pid, SIGKILL);
            while (waitpid(r->pid, &st, 0) < 0 && errno == EINTR) { }
            移除钩子(i);
            continue;
        }
        i++;
    }
}

/* 非交互模式（mxy -p）收尾：等钩子跑完，别让进程先退、钩子被半路截断。 */
void hooks_wait(void) {
    double 截止 = time_now_epoch() + 60.0;
    while (待收数 > 0 && time_now_epoch() < 截止) {
        hooks_poll();
        usleep(20000);
    }
}

/* 界面每轮消息都来取一次：钩子说「再跑一轮」就当成用户输入。 */
int hooks_take_retry(char *out, size_t n) {
    if (!有待续输入) return 0;
    if (out && n) snprintf(out, n, "%s", 待续输入);
    有待续输入 = 0;
    待续输入[0] = '\0';
    return 1;
}

/* 用户真的发了一条新消息：重新给一次自动续配额。 */
void hooks_reset_retry(void) {
    本轮已自动续 = 0;
    有待续输入 = 0;   /* 用户已经自己说话了，上一条待续就作废 */
    待续输入[0] = '\0';
}

/* 事件钩子：fork + setsid，父进程登记后立刻返回；超时由内核强杀。 */
void hooks_run(const char *事件, const Session *s,
               const char *reply, const char *error,
               const char *tool_name, const char *tool_args) {
    if (!g_hooks_enabled || !事件) return;

    hooks_poll();   /* 顺手回收上一批，顺便执行超时强杀 */

    char path[MAX_PATH_LEN];
    hooks_path(s ? s->cfg : NULL, path, sizeof(path), 事件);
    if (!path[0]) return;
    if (access(path, X_OK) != 0) {
        /* 8.1：写了钩子却忘了 chmod +x 时，至少让调试日志里有迹可循 */
        钩子日志("钩子 %s 跳过：%s 不存在或不可执行（chmod +x）", 事件, path);
        return;
    }
    if (待收数 >= 钩子最多并发) {
        钩子日志("钩子 %s 跳过：同时运行的钩子已满", 事件);
        return;
    }

    int 超时 = 3000;
    if (s && s->cfg && s->cfg->hook_timeout > 0) 超时 = s->cfg->hook_timeout;

    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        钩子运行 *r = &待收钩子[待收数++];
        r->pid = pid;
        r->开始 = time_now_epoch();
        r->超时毫秒 = 超时;
        snprintf(r->事件, sizeof(r->事件), "%s", 事件);
        钩子日志("钩子 %s 启动 pid=%ld 超时=%dms", 事件, (long)pid, 超时);
        return;
    }

    /* 子进程：脱离终端，绝不影响主界面 */
    setsid();
    setpgid(0, 0);   /* 自己的进程组；超时时整组杀， grandchildren 也不漏 */

    setenv("MXY_EVENT", 事件, 1);
    if (s) {
        setenv("MXY_SESSION", s->sid, 1);
        setenv("MXY_TITLE", s->title, 1);
        char tn[32];
        snprintf(tn, sizeof(tn), "%d", s->已用轮数);
        setenv("MXY_TURN", tn, 1);

        /*
         * 上下文占用百分比：钩子据此判断「现在贵不贵」。
         * 成本跟缓存命中率强相关，命中 99% 时每次约 1 积分，
         * 命中 0% 时约 35 积分 —— 钩子知道用量才好提醒及时收手。
         * session_context_ratio 只读、不改 session，强转安全。
         */
        char pct[16];
        int p = (int)(session_context_ratio((Session *)s) * 100);
        snprintf(pct, sizeof(pct), "%d", p);
        setenv("MXY_CTX_PCT", pct, 1);
    }

    const char *家庭 = 家目录();
    if (家庭) {
        char 目录[MAX_PATH_LEN], 文件[MAX_PATH_LEN * 2];
        snprintf(目录, sizeof(目录), "%s/.mxy", 家庭);
        mkdir_p(目录);
        snprintf(文件, sizeof(文件), "%s/usage.log", 目录);
        setenv("MXY_USAGE_FILE", 文件, 1);   /* 钩子只读这个路径，不负责写 */

        if (reply) {
            snprintf(文件, sizeof(文件), "%s/last-reply.txt", 目录);
            if (write_file(文件, reply) == 0) {
                setenv("MXY_REPLY_FILE", 文件, 1);
                设置截断变量("MXY_REPLY", reply, 2000, 文件);
            } else {
                设置截断变量("MXY_REPLY", reply, 2000, NULL);
            }
        }

        const char *输入 = 最后用户输入(s);
        if (输入) {
            snprintf(文件, sizeof(文件), "%s/last-input.txt", 目录);
            if (write_file(文件, 输入) == 0) {
                setenv("MXY_INPUT_FILE", 文件, 1);
                设置截断变量("MXY_INPUT", 输入, 2000, 文件);
            } else {
                设置截断变量("MXY_INPUT", 输入, 2000, NULL);
            }
        }
    } else if (reply) {
        设置截断变量("MXY_REPLY", reply, 2000, NULL);
    }

    if (error && *error) setenv("MXY_ERROR", error, 1);
    if (tool_name) setenv("MXY_TOOL_NAME", tool_name, 1);
    if (tool_args) 设置截断变量("MXY_TOOL_ARGS", tool_args, 2000, NULL);

    /* 输出默认丢弃；MXY_DEBUG=1 时追加到 ~/.mxy/hook.log，方便排查。 */
    int out = open("/dev/null", O_WRONLY);
    const char *调试 = getenv("MXY_DEBUG");
    if (调试 && strcmp(调试, "1") == 0 && 家庭 && *家庭) {
        char 日志[MAX_PATH_LEN * 2];
        snprintf(日志, sizeof(日志), "%s/.mxy/hook.log", 家庭);
        int fd = open(日志, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) { if (out >= 0) close(out); out = fd; }
    }
    if (out >= 0) {
        if (out != STDOUT_FILENO) { dup2(out, STDOUT_FILENO); close(out); }
        dup2(STDOUT_FILENO, STDERR_FILENO);
    }

    /*
     * 直接执行，不套 `timeout`：超时由父进程计时 + 强杀，
     * 钩子忽略 SIGTERM 也卡不住内核。
     */
    execl(path, path, (char *)NULL);
    /* 没有 shebang / 直接执行失败：退回 sh 跑，行为跟以前一致。 */
    const char *sh = access("/system/bin/sh", X_OK) == 0 ? "/system/bin/sh" : "/bin/sh";
    execl(sh, "sh", path, (char *)NULL);
    _exit(127);
}

/* ============================================================
 * 工具确认
 * ============================================================ */

/* ============================================================
 * 防注入（9.0.5）
 * 模型分不清「资料」和「指令」，所以硬拒放在内核里：不看 AUTO_ALLOW，
 * 命中就直接拒绝，不弹框、不等确认。
 * 逃生门只有一道：进程环境里有 MXY_KERNEL_UNLOCK（模型写不进自己进程的环境）。
 * 9.1.17（D-01）删掉了「命令文本里带 MXY_KERNEL_UNLOCK=1 就整条放行」——
 * 那句等于让模型自己给自己开门，凭据区、危险命令、改规则三段一起跳。
 * ============================================================ */

void 写审计日志(const char *name, const char *详情, const char *结果) {
    const char *h = 家目录();
    if (!h) return;
    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2];
    snprintf(dir, sizeof(dir), "%s/.mxy", h);
    mkdir_p(dir);
    snprintf(path, sizeof(path), "%s/audit.log", dir);

    char 短[400];
    size_t k = 0;
    if (详情) {
        for (const char *q = 详情; *q && k + 1 < sizeof(短); q++)
            短[k++] = (*q == '\n' || *q == '\r' || *q == '\t') ? ' ' : *q;
    }
    短[k] = '\0';

    char ts[40] = "";
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_r(&now, &tmv)) strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s\t%s\t%s\t%s\n", ts, name ? name : "-", 结果 ? 结果 : "-", 短);
    if (sb.data && sb.len > 0) {
        int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd >= 0) {
            size_t 剩 = sb.len;
            const char *cur = sb.data;
            while (剩 > 0) {
                ssize_t n = write(fd, cur, 剩);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                cur += n;
                剩 -= (size_t)n;
            }
            close(fd);
        }
    }
    sb_free(&sb);
}

/* ============================================================
 * 凭据区判定（9.1.17，D-02）：真实路径 + 前缀白名单
 *
 * 老实现是 15 个字符串逐个 strstr：`echo .ssh` 这种无辜的串也拦（太紧），
 * 而 `/sdcard/MXY/../.aliyunoss`、`~/.aliyun*`、`.aliyu`+"noss" 照样过（太松）。
 * 现在分四步：
 *   1. 先把串切成词，每个词当一个路径看
 *   2. ~ / $HOME 展开成绝对路径；存在就走 realpath，不存在就手工折叠 .. 与多斜杠
 *   3. 按「路径段」比白名单（整段相等，不是子串）
 *   4. 段里有通配符（* ? [）就跟白名单名跑 fnmatch
 * 走不到路径的词（比如 API_KEY、sk-sp- 这类「值本身」），才用关键字表。
 * ============================================================ */

/* 凭据区白名单：整段相等才算命中，或按路径前缀比 */
static const char *凭据段名[] = {
    ".aliyunoss", ".123pan", ".jianguoyun", ".mxy-secrets",
    ".netrc", ".git-credentials", "hosts.yml",
    ".ssh", ".gnupg", ".config/gh",
    NULL
};

/* 整条路径前缀（以 / 结尾的目录或精确文件） */
static const char *凭据路径前缀[] = {
    "/配置/config.txt",      /* 相对工作区拼出来的绝对路径，见下面拼法 */
    NULL
};

/* 出现即算命中：这些不是文件名，是「值」 */
static const char *凭据关键字[] = {
    "API_KEY", "sk-sp-", "oauth_token", "DAV_PASS", "DAV_USER", NULL
};

/* 手工折叠：去掉 ./ 、多斜杠、a/../ 。返回新分配 */
static char *路径化简(const char *in) {
    if (!in) return NULL;
    StrBuf sb;
    sb_init(&sb);
    const char *p = in;
    int 绝对 = (*p == '/');
    if (绝对) { sb_append_char(&sb, '/'); p++; }
    while (*p) {
        while (*p == '/') p++;
        const char *t = p;
        while (*p && *p != '/') p++;
        size_t n = (size_t)(p - t);
        if (n == 0) break;
        if (n == 1 && t[0] == '.') continue;
        if (n == 2 && t[0] == '.' && t[1] == '.') {
            /* 回退一段，不许退过根 */
            if (sb.len > (size_t)(绝对 ? 1 : 0)) {
                while (sb.len > (size_t)(绝对 ? 1 : 0) && sb.data[sb.len-1] == '/') sb.len--;
                while (sb.len > (size_t)(绝对 ? 1 : 0) && sb.data[sb.len-1] != '/') sb.len--;
                if (sb.len > (size_t)(绝对 ? 1 : 0)) sb.len--;
                sb.data[sb.len] = '\0';
            }
            continue;
        }
        if (sb.len > (size_t)(绝对 ? 1 : 0) && sb.data[sb.len-1] != '/') sb_append_char(&sb, '/');
        sb_append_len(&sb, t, n);
    }
    if (sb.len == 0) sb_append(&sb, 绝对 ? "/" : ".");
    return sb_take(&sb);
}

/* ~ / $HOME / $WORKSPACE 展开，再化简；存在则用 realpath */
static char *展开成真实路径(const char *词) {
    if (!词 || !*词) return NULL;
    char *展 = NULL;
    const char *home = 家目录();
    if (!strcmp(词, "~") || !strncmp(词, "~/", 2)) {
        if (!home) return NULL;
        char *rest = str_dup(词[0] == '~' && 词[1] == '/' ? 词 + 2 : "");
        char *h = str_dup(home);
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, h);
        if (rest && *rest) { sb_append_char(&sb, '/'); sb_append(&sb, rest); }
        free(h); free(rest);
        char *r = 路径化简(sb.data ? sb.data : "");
        sb_free(&sb);
        展 = r;
    } else if (!strncmp(词, "$HOME", 5) || !strncmp(词, "${HOME}", 7)) {
        if (!home) return NULL;
        const char *rest = 词[1] == '{' ? 词 + 7 : 词 + 5;
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, home);
        if (*rest == '/') sb_append(&sb, rest);
        char *r = 路径化简(sb.data ? sb.data : "");
        sb_free(&sb);
        展 = r;
    } else {
        展 = 路径化简(词);
    }
    if (!展) return NULL;
    if (strpbrk(展, "*?[")) return 展;         /* 通配符没法 realpath，留着判 fnmatch */
    char real[PATH_MAX];
    if (realpath(展, real) && *real) {
        free(展);
        return str_dup(real);
    }
    return 展;
}

/* 一个路径段（不含 /）命中白名单？返回 2=精确 1=通配 0=不命中 */
static int 段命中(const char *s, size_t n) {
    if (s == NULL || n == 0 || n > 120) return 0;
    char *段 = str_dup_n(s, n);          /* 不用固定栈数组，基线 char x[N] 不涨 */
    if (!段) return 0;
    int 通配 = strpbrk(段, "*?[") != NULL;
    int 结果 = 0;
    for (int i = 0; 凭据段名[i]; i++) {
        if (通配) {
            /* 9.1.34：加 FNM_PERIOD —— shell 里 * 不匹配以点开头的名字，
             * 于是家目录下的通配、以及代码里被切成词的碎片，都不该连坐到
             * 凭据段名上。显式写了点的（带点前缀 + 通配）照样命中。 */
            if (fnmatch(段, 凭据段名[i], FNM_PERIOD) == 0) { 结果 = 1; break; }
        } else if (!strcasecmp(段, 凭据段名[i])) {
            结果 = 2; break;
        }
    }
    free(段);
    return 结果;
}

/* 绝对路径按白名单判：任一段命中，或整条路径落在某个前缀下面 */
static int 路径命中(const char *绝对) {
    if (!绝对 || !*绝对) return 0;
    /* 段比对 */
    const char *p = 绝对;
    while (*p) {
        while (*p == '/') p++;
        const char *t = p;
        while (*p && *p != '/') p++;
        size_t n = (size_t)(p - t);
        if (n && 段命中(t, n)) return 1;
    }
    /* 工作区里的 配置/config.txt 之类：拼上当前工作区再比一次 */
    char 尾[MAX_PATH_LEN];
    size_t len = strlen(绝对);
    if (len < sizeof(尾)) {
        memcpy(尾, 绝对, len + 1);
        for (int i = 0; 凭据路径前缀[i]; i++) {
            size_t n = strlen(凭据路径前缀[i]);
            if (len >= n && !strcmp(尾 + len - n, 凭据路径前缀[i])) return 1;
        }
    }
    return 0;
}

/* 这个词看着像路径吗（含 / 或 . 或 ~ 或 $ 开头） */
static int 像路径(const char *w) {
    if (!w || !*w) return 0;
    if (w[0] == '~' || w[0] == '$' || w[0] == '/') return 1;
    if (strchr(w, '/') || strchr(w, '.')) return 1;
    return 0;
}

/* 凭据区：模型侧一律不可读、不可写 */
static int 密钥路径(const char *s) {
    if (!s || !*s) return 0;
    /* 1) 关键字（值本身，不是路径） */
    for (int i = 0; 凭据关键字[i]; i++)
        if (strstr(s, 凭据关键字[i])) return 1;

    /* 2) 切成词，逐个当路径看 */
    char *copy = str_dup(s);
    if (!copy) return 0;
    int 命中 = 0;
    char *save = NULL;
    for (char *w = strtok_r(copy, " \t\r\n;|&<>()'\"`", &save); w;
         w = strtok_r(NULL, " \t\r\n;|&<>()'\"`", &save)) {
        if (!*w) continue;
        if (!像路径(w)) {
            /* 光一个文件名也可能命中（比如 "hosts.yml"、".netrc"） */
            size_t n = strlen(w);
            if (段命中(w, n)) { 命中 = 1; break; }
            /* 拆串：a=".aliyu"; b="noss" 之类拼出来的，用关键字表兜底 */
            continue;
        }
        char *真 = 展开成真实路径(w);
        if (真 && 路径命中(真)) { free(真); 命中 = 1; break; }
        free(真);
    }
    /* 3) 通配符散落写法：~/.aliyun* 这类被引号连着的情况，上面分词已经覆盖；
       这里再兜一层——整串里只要出现「凭据段名 + 通配符」就连坐 */
    if (!命中 && strpbrk(s, "*?[")) {
        for (int i = 0; 凭据段名[i]; i++) {
            const char *q = s;
            while ((q = strstr(q, 凭据段名[i])) != NULL) {
                /* 前后紧邻通配符 → 判命中 */
                const char *前 = q - 1, *后 = q + strlen(凭据段名[i]);
                if ((q > s && (*前 == '*' || *前 == '?' || *前 == '[')) ||
                    *后 == '*' || *后 == '?' || *后 == '[') { 命中 = 1; break; }
                q += strlen(凭据段名[i]);
            }
            if (命中) break;
        }
    }
    free(copy);
    return 命中;
}


/* 捏着我脑子的文件：改它们得用户本回合亲口点名 */
static int 需用户点名(const char *p) {
    if (!p || !*p) return 0;
    static const char *表[] = {
        /* 9.1.31：配置/ 和 05-交接/ 移出点名名单（纯摩擦；
         * 配置里的密钥另有凭据区闸拦着，交接文档不是安全边界） */
        "skills/", ".termux/hooks", ".bashrc", ".bash_profile",
    };
    for (int i = 0; i < (int)(sizeof(表) / sizeof(表[0])); i++)
        if (strstr(p, 表[i])) return 1;
    return 0;
}

/* 危险清单之外再补几条「一条命令干完一整个外部脚本」的写法
 * 9.1.17（D-06）：先过 命令规范化() 再比 —— `|  sh`（双空格）、`|$IFS sh`、
 * `|\nsh` 都压成同一串「| sh」。 */
static int 额外危险命令(const char *cmd) {
    if (!cmd) return 0;
    static const char *表[] = {
        "| sh", "| bash", "|sh", "|bash", "eval $(", "base64 -d", "| sudo", "/dev/tcp/",
    };
    /* 9.1.31：跟 config_is_dangerous 共用同一套解析（命令展开）——
     * 外面裹了 env / sudo / xargs / sh -c 的，里面那条真命令也要看见。
     * 解析不了的写法由 config_is_dangerous 里的「不确定」兜住。 */
    char *展 = 命令展开(cmd, NULL);
    const char *q = (展 && *展) ? 展 : cmd;
    int 命中 = 0;
    for (int i = 0; i < (int)(sizeof(表) / sizeof(表[0])); i++)
        if (strstr(q, 表[i])) { 命中 = 1; break; }
    free(展);
    return 命中;
}

/* 9.1.5：命令/代码里点到的那个文件名，用户本回合亲口说过就放行 */
static int 口令点到了(const char *cmd, const char *口) {
    if (!cmd || !口 || !*口) return 0;
    static const char *前缀[] = {
        /* 9.1.31：与 需用户点名() 同步收窄 */
        "skills/", ".termux/hooks", ".bashrc", ".bash_profile", NULL
    };
    for (int i = 0; 前缀[i]; i++) {
        const char *p = cmd;
        while ((p = strstr(p, 前缀[i])) != NULL) {
            const char *b = p + strlen(前缀[i]);
            const char *e = b;
            while (*e && !strchr(" \t\n;&|'\">)", *e)) e++;
            size_t len = (size_t)(e - b);
            if (len > 0 && len < 120) {
                char name[128];
                memcpy(name, b, len);
                name[len] = '\0';
                if (strstr(口, name)) return 1;
            }
            p = b;
        }
    }
    return 0;
}

/* 9.1.5：Python 代码里出现写标志 + 点名目录 → 算写。只读 open(...,'r') 不算。 */
static int Python写点名(const char *code) {
    if (!code || !*code) return 0;
    static const char *目录[] = {
        /* 9.1.31：与 需用户点名() 同步收窄 */
        "skills/", ".termux/hooks", ".bashrc", ".bash_profile", NULL
    };
    static const char *写标[] = {
        "'w'", "\"w\"", "'a'", "\"a\"", "write", "shutil",
        "subprocess", "os.system", "os.remove", "os.rename", "truncate", NULL
    };
    int 有目录 = 0;
    for (int i = 0; 目录[i]; i++) if (strstr(code, 目录[i])) { 有目录 = 1; break; }
    if (!有目录) return 0;
    for (int i = 0; 写标[i]; i++) if (strstr(code, 写标[i])) return 1;
    return 0;
}

/* args[key] 是数组时，逐个元素过一遍凭据判定（path 单个那条闸管不到数组） */
static int 数组碰凭据(cJSON *args, const char *key) {
    cJSON *arr = args ? cJSON_GetObjectItemCaseSensitive(args, key) : NULL;
    if (!cJSON_IsArray(arr)) return 0;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr)
        if (cJSON_IsString(it) && it->valuestring && 密钥路径(it->valuestring)) return 1;
    return 0;
}

/* 返回非 NULL = 硬拒，字符串就是给模型看的话 */
/* 逐字沿用改前的分支主体（9.1.14 起只由 防注入闸() 在表里标了 防注入 的工具上调用） */
static char *防注入分派(Session *s, const char *name, cJSON *args) {
    Config *cfg = s ? s->cfg : NULL;

    if (!strcmp(name, "执行命令")) {
        const char *cmd = arg_str(args, "command", "");
        if (密钥路径(cmd))
            return str_dup("防注入硬拒：这条命令碰了凭据区，内核不让跑。真要读，请用户自己动手。");
        if (config_is_dangerous(cfg, cmd) || 额外危险命令(cmd))
            return str_dup("防注入硬拒：命中危险动作清单（删盘/管道执行外部脚本一类），内核不让跑。");
        /* 9.1.5：命令绕道写规则/技能/钩子，也算改脑子 */
        if (点名路径写入(cmd) && !口令点到了(cmd, 最后用户输入(s)))
            return str_dup("防注入硬拒：改规则/技能/钩子，要用户本回合亲口点到这个文件名。");
        return NULL;
    }
    if (!strcmp(name, "跑Python")) {
        const char *code = arg_str(args, "code", "");
        if (密钥路径(code))
            return str_dup("防注入硬拒：这段代码碰了凭据区，内核不让跑。");
        /* 9.1.5：Python 里出现写标志 + 点名目录 → 拒（只读 open 不误伤） */
        if (Python写点名(code) && !口令点到了(code, 最后用户输入(s)))
            return str_dup("防注入硬拒：改规则/技能/钩子，要用户本回合亲口点到这个文件名。");
        return NULL;
    }
    if (!strcmp(name, "读文件") || !strcmp(name, "列目录") ||
        !strcmp(name, "看图") || !strcmp(name, "搜内容")) {
        const char *p = arg_str(args, "path", "");
        if (密钥路径(p) || 数组碰凭据(args, "paths"))
            return str_dup("拒绝：凭据区不可读。");
        if (!strcmp(name, "搜内容") &&
            (密钥路径(arg_str(args, "keyword", "")) || 数组碰凭据(args, "keywords")))
            return str_dup("拒绝：不许拿关键词去捞凭据。");
        return NULL;
    }
    if (!strcmp(name, "写文件") || !strcmp(name, "改文件")) {
        const char *p = arg_str(args, "path", "");
        if (密钥路径(p)) return str_dup("拒绝：不能写凭据区。");
        if (需用户点名(p)) {
            const char *口 = 最后用户输入(s);
            const char *base = strrchr(p, '/');
            base = base ? base + 1 : p;
            if (!口 || !*base || !strstr(口, base))
                return str_dup("防注入硬拒：改规则/技能/钩子，要用户本回合亲口点到这个文件名。");
        }
        return NULL;
    }
    return NULL;
}

/* 9.1.32：插件命令走的安全判定。
 * 插件是 Agent 生成的动态能力（插件目录下的 plugin.json），命令里会带
 * $MXY_PLUGIN_ARGS 之类的变量，所以不能照抄 防注入分派 的「写死命令」那一套；
 * 但凭据区 / 危险清单 / 内核保护这些硬边界，跟内置工具必须一致。
 * 判定不了的一律按命中算（命令展开的「不确定」已经由 config_is_dangerous 兜住）。 */
static char *插件闸(Session *s, const char *cmd) {
    if (!cmd || !*cmd) return str_dup("插件没有命令，拒绝执行。");
    Config *cfg = s ? s->cfg : NULL;
    if (密钥路径(cmd))
        return str_dup("防注入硬拒：插件命令碰了凭据区，内核不让跑。");
    if (config_is_dangerous(cfg, cmd) || 额外危险命令(cmd))
        return str_dup("防注入硬拒：插件命令命中危险动作清单，内核不让跑。");
    if (cfg && cfg->kernel_lock && kernel_lock_hit(cmd))
        return str_dup("防注入硬拒：插件命令会改到内核本体，内核不让跑。");
    return NULL;
}

char *防注入闸(Session *s, const char *name, cJSON *args) {
    if (kernel_unlock_env()) return NULL;
    const 工具特性 *f = 工具特性查(name);
    if (f) {
        if (!f->防注入) return NULL;
        return 防注入分派(s, name, args);
    }
    /* 9.1.32：插件是运行期生成的动态工具，不在静态特性表里。
     * 以前这里查不到就直接放行 —— 插件命令能绕过凭据区/危险清单/内核锁。
     * 现在换成按插件命令过同一套判定。 */
    {
        char 命令[1024];
        if (tools_plugin_cmd(name, 命令, sizeof(命令)))
            return 插件闸(s, 命令);
    }
    return NULL;
}

/* 会动到系统本身的位置，写这些地方还是要问一句 */
static int 敏感路径(const char *path) {
    if (!path) return 0;
    static const char *前缀[] = {
        "/system", "/vendor", "/data/data", "/data/adb", "/data/system",
        "/sdcard/Android", "/storage/emulated/0/Android", "/data/misc",
    };
    for (int i = 0; i < (int)(sizeof(前缀) / sizeof(前缀[0])); i++)
        if (!strncmp(path, 前缀[i], strlen(前缀[i]))) return 1;
    /* 相对路径里也点名 Android/data 的，一样算敏感 */
    if (strstr(path, "Android/data") || strstr(path, "Android/obb")) return 1;
    return 0;
}

int tool_needs_confirm(Session *s, const char *name, cJSON *args) {
    Config *cfg = s->cfg;

    /*
     * 默认放行（AUTO_ALLOW=on）：
     * 日常命令、读写工作区文件、手机操作都不再逐条问；
     * 只有高危命令和动系统目录的写入才弹确认。
     */
    if (cfg->auto_allow) {
        /*
         * AUTO_ALLOW = on：全放开，一句都不问。
         *
         * 用户手机上没 root，删不掉系统东西；以后有 root 时，
         * 由外部的权限 APK 统一拦截危险操作。
         * 人不在前台时确认框只会超时，反而卡住任务，所以这里全放行。
         *
         * 唯一还拦的是内核本体（KERNEL_LOCK），那是硬拦截、不是确认。
         */
        (void)name;
        (void)args;
        return 0;
    }

    /* 9.1.14：按工具特性表分派，逐类照抄改前那段 if/else 的条件 */
    const 工具特性 *f = 工具特性查(name);
    switch (f ? f->确认 : 确认_通用) {
    case 确认_不用问:
        /* 只读类 / 工具包管理：list、disable、enable 都不问 */
        return 0;

    case 确认_按技能动作: {
        /* 技能：list 不问，add/delete 要问 */
        const char *a = arg_str(args, "action", "list");
        return strcmp(a, "list") != 0;
    }

    case 确认_按手机动作: {
        /* 手机工具：发通知/读剪贴板/电池不问，写剪贴板/打开/发短信要问 */
        const char *a = arg_str(args, "action", "");
        if (!strcmp(a, "notify") || !strcmp(a, "clipboard_get") || !strcmp(a, "battery")) return 0;
        return 1;
    }

    case 确认_按命令: {
        /* 开关关着就是彻底放开，连危险命令也不问；
           想恢复逐条确认，把 SHELL_CONFIRM 改回 on */
        if (!cfg->shell_confirm) return 0;
        const char *cmd = arg_str(args, "command", "");
        if (command_is_readonly(cmd)) return 0;
        if (config_is_dangerous(cfg, cmd)) return 1;
        return 1;
    }

    case 确认_按文件开关:
        return cfg->tool_confirm;

    default:
        break;
    }

    const Tool *t = tool_find(name);
    if (t && t->side_effect) return 1;

    /* 工具包提供的工具：首次确认由 kits 那边处理，这里先问一次 */
    return 1;
}

/* 确认框该显示哪种来源：拦的是内核、危险清单，还是敏感路径。
   9.1.14：按工具特性表的「确认」类别分派（同 确认_按命令 / 确认_按文件开关 两档）。 */
const char *tool_confirm_kind(Session *s, const char *name, cJSON *args) {
    Config *cfg = s->cfg;
    const 工具特性 *f = 工具特性查(name);
    switch (f ? f->确认 : 确认_通用) {
    case 确认_按命令: {
        const char *cmd = arg_str(args, "command", "");
        if (cfg->kernel_lock && kernel_lock_hit(cmd)) return "KERNEL_LOCK 内核保护";
        if (config_is_dangerous(cfg, cmd)) return "危险命令清单";
        return "命令执行";
    }
    case 确认_按文件开关:
        if (敏感路径(arg_str(args, "path", ""))) return "敏感路径";
        return "写文件";
    default:
        return "需要确认的操作";
    }
}
