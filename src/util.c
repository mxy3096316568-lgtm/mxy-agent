/*
 * util.c —— 通用工具实现
 * 本文件主要函数：
 *   sb_append    往 StrBuf 追加
 *   path_join    拼路径
 *   utf8_safe_len 取不会切断汉字的字节数
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* ============================================================
 * 动态字符串
 * ============================================================ */

void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

/* 9.1.30：OOM 退出前的收尾钩子；main 里指向 term_restore_now，没挂就跳过 */
void (*g_mxy_fatal_cleanup)(void) = NULL;

/* 9.1.31：OOM 时「恢复终端 → 尽力存一次会话 → 直接退出」。
 * 已经在收尾里了（收尾自己又 OOM）就只退出，不再递归。 */
void (*g_mxy_fatal_save)(void) = NULL;
static int g_mxy_fatal_busy = 0;

void sb_clear(StrBuf *sb) {
    sb->len = 0;
    if (sb->data) sb->data[0] = '\0';
}

void sb_reserve(StrBuf *sb, size_t need) {
    if (sb->cap >= need) return;
    size_t cap = sb->cap ? sb->cap : 128;
    while (cap < need) cap *= 2;
    char *p = realloc(sb->data, cap);
    if (!p) {
        /* 9.1.30：raw/alt 模式下直接 exit 会把终端留在乱七八糟的状态，
         * 退出前调一次收尾钩子（main 里指向 term_restore_now）。
         * 用函数指针、不直接调：测试会单独链接 util.c，缺符号就编不过。
         * 9.1.31：恢复终端后再尽力存一次会话（main 里挂的钩子）。
         * 收尾本身又遇上分配失败（g_mxy_fatal_busy 已置）就只退出，
         * 不会递归、不会卡住；这里用 _exit 不走 exit 的 atexit 清理。 */
        fprintf(stderr, "内存不够了\n");
        if (!g_mxy_fatal_busy) {
            g_mxy_fatal_busy = 1;
            if (g_mxy_fatal_cleanup) g_mxy_fatal_cleanup();
            if (g_mxy_fatal_save) g_mxy_fatal_save();
        }
        fflush(NULL);
        _exit(1);
    }
    sb->data = p;
    sb->cap = cap;
    if (sb->len == 0) sb->data[0] = '\0';
}

void sb_append_len(StrBuf *sb, const char *s, size_t n) {
    if (!s || n == 0) return;
    sb_reserve(sb, sb->len + n + 1);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_append(StrBuf *sb, const char *s) {
    if (s) sb_append_len(sb, s, strlen(s));
}

void sb_append_char(StrBuf *sb, char c) {
    sb_reserve(sb, sb->len + 2);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[2048];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;

    if ((size_t)n < sizeof(tmp)) {
        sb_append_len(sb, tmp, (size_t)n);
        return;
    }
    /* 超长了，按需要的长度再格式化一次 */
    char *big = malloc((size_t)n + 1);
    if (!big) return;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_append_len(sb, big, (size_t)n);
    free(big);
}

char *sb_take(StrBuf *sb) {
    char *p = sb->data;
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    return p ? p : str_dup("");
}

/* ============================================================
 * 文件
 * ============================================================ */

char *read_file_limited(const char *path, size_t max_bytes,
                        size_t *out_len, int *truncated) {
    if (out_len) *out_len = 0;
    if (truncated) *truncated = 0;

    FILE *f = fopen(path, "rb");
    if (!f) return NULL;

    StrBuf sb;
    sb_init(&sb);

    char buf[8192];
    size_t left = max_bytes;
    while (left > 0) {
        size_t want = left < sizeof(buf) ? left : sizeof(buf);
        size_t n = fread(buf, 1, want, f);
        if (n > 0) {
            sb_append_len(&sb, buf, n);
            left -= n;
        }
        if (n < want) {
            if (ferror(f)) {
                sb_free(&sb);
                fclose(f);
                return NULL;
            }
            break;
        }
    }

    /* Probe one byte only: detect truncation without loading the rest. */
    if (left == 0) {
        int c = fgetc(f);
        if (c != EOF) {
            if (truncated) *truncated = 1;
        } else if (ferror(f)) {
            sb_free(&sb);
            fclose(f);
            return NULL;
        }
    }

    if (fclose(f) != 0) {
        sb_free(&sb);
        return NULL;
    }
    if (out_len) *out_len = sb.len;
    return sb_take(&sb);
}

char *read_file(const char *path, size_t *out_len) {
    /* 9.1.30：整读加个上限（64MB），超了直接报错，不硬读进内存 */
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
        (unsigned long long)st.st_size > 64ULL * 1024ULL * 1024ULL) {
        errno = EFBIG;
        if (out_len) *out_len = 0;
        return NULL;
    }
    return read_file_limited(path, (size_t)-1, out_len, NULL);
}

int write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = content ? strlen(content) : 0;
    if (n && fwrite(content, 1, n, f) != n) {
        int saved = errno;
        fclose(f);
        errno = saved;
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int mkdir_p(const char *path) {
    if (!path || !*path) return -1;
    if (dir_exists(path)) return 0;
    char *tmp = str_dup(path);
    if (!tmp) return -1;
    size_t len = strlen(tmp);

    /* 去掉结尾的斜杠 */
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
            free(tmp);
            return -1;
        }
        *p = '/';
    }
    int rc = (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
    free(tmp);
    return rc;
}

long file_mtime(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (long)st.st_mtime;
}

/* ============================================================
 * 字符串
 * ============================================================ */

char *base64_encode(const unsigned char *data, size_t len) {
    static const char 表[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!data && len) return NULL;
    if (len > ((size_t)-1 - 2) / 4 * 3) return NULL;
    size_t out_len = (len + 2) / 3 * 4;
    char *out = malloc(out_len + 1);
    if (!out) return NULL;
    size_t i = 0, o = 0;
    while (i + 3 <= len) {
        unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i+1] << 8) | data[i+2];
        out[o++] = 表[(v >> 18) & 63]; out[o++] = 表[(v >> 12) & 63];
        out[o++] = 表[(v >> 6) & 63];  out[o++] = 表[v & 63];
        i += 3;
    }
    if (i < len) {
        unsigned v = (unsigned)data[i] << 16;
        int 剩 = (int)(len - i);
        if (剩 == 2) v |= (unsigned)data[i+1] << 8;
        out[o++] = 表[(v >> 18) & 63]; out[o++] = 表[(v >> 12) & 63];
        out[o++] = 剩 == 2 ? 表[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return out;
}

char *str_dup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

char *str_dup_n(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *str_trim_inplace(char *s) {
    if (!s) return s;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    return s;
}

int str_starts(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

int str_ends(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t ls = strlen(s), lf = strlen(suffix);
    if (lf > ls) return 0;
    return strcmp(s + ls - lf, suffix) == 0;
}

int str_ieq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

char *str_lower_dup(const char *s) {
    if (!s) return NULL;
    char *p = str_dup(s);
    for (char *q = p; *q; q++) *q = (char)tolower((unsigned char)*q);
    return p;
}

/*
 * 命令规范化（9.1.17，D-06）：三处判定共用一张「意思一样就长一样」的串。
 *   - `\` + 换行：续行，整对丢掉
 *   - `\` + 别的字符：转义，只留后一个字（\" → "）
 *   - $IFS / ${IFS} → 一个空格
 *   - 连续空白（空格/制表/换行/回车）压成一个空格，头尾不要空格
 * 引号本身留着 —— 结构判定（去引号副本、literal_inspection）还要靠它们。
 */
char *命令规范化(const char *cmd) {
    if (!cmd) return str_dup("");
    StrBuf sb;
    sb_init(&sb);
    int 上空格 = 1;                 /* 开头不留空格 */
    for (size_t i = 0; cmd[i]; ) {
        char ch = cmd[i];
        if (ch == '\\' && cmd[i+1] == '\n') { i += 2; continue; }
        if (ch == '\\' && cmd[i+1] == '\r' && cmd[i+2] == '\n') { i += 3; continue; }
        if (ch == '\\' && cmd[i+1]) { ch = cmd[i+1]; i += 2; }   /* 转义：留后一个字 */
        else if (ch == '$' && !strncmp(cmd + i, "${IFS}", 6)) { ch = ' '; i += 6; }
        else if (ch == '$' && !strncmp(cmd + i, "$IFS", 4)) { ch = ' '; i += 4; }
        else i++;
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            if (!上空格) { sb_append_char(&sb, ' '); 上空格 = 1; }
        } else {
            sb_append_char(&sb, ch);
            上空格 = 0;
        }
    }
    if (sb.len > 0 && sb.data[sb.len-1] == ' ') sb.data[--sb.len] = '\0';
    return sb_take(&sb);
}

char *sh_quote(const char *s) {
    if (!s) s = "";
    StrBuf sb;
    sb_init(&sb);
    sb_append_char(&sb, '\'');
    for (const char *p = s; *p; p++) {
        if (*p == '\'') sb_append(&sb, "'\\''");
        else sb_append_char(&sb, *p);
    }
    sb_append_char(&sb, '\'');
    return sb_take(&sb);
}

static int curl_能跑(const char *path) {
    if (!path || !*path) return 0;
    char *q = sh_quote(path);
    StrBuf cmd;
    sb_init(&cmd);
    sb_printf(&cmd, "%s --version >/dev/null 2>&1", q);
    free(q);
    int rc = system(cmd.data ? cmd.data : "");
    sb_free(&cmd);
    return rc == 0;
}

const char *find_curl(const char *override) {
    static char 选中的[512];

    if (override && *override) {
        snprintf(选中的, sizeof(选中的), "%s", override);
        return 选中的;
    }
    if (选中的[0]) return 选中的;

    const char *候选[14];
    int n = 0;
    char prefix_path[512], private_path[512];
    const char *prefix = getenv("PREFIX");
    if (!prefix || !*prefix) prefix = "/data/data/com.termux/files/usr";
    if (*prefix) {
        snprintf(prefix_path, sizeof(prefix_path), "%s/bin/curl", prefix);
       候选[n++] = prefix_path;
    }
   候选[n++] = "curl";
    /* 私有 curl：安装器装到 $prefix/libexec/mxy-curl-<版本>/，版本号随包走，
       所以别写死，扫一遍 libexec 挑出 mxy-curl-* 前缀的目录。 */
    static char 私有候选[4][512];
    int 私有数 = 0;
    char libexec[512];
    snprintf(libexec, sizeof(libexec), "%s/libexec", prefix);
    DIR *d = opendir(libexec);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL && 私有数 < 4) {
            if (strncmp(e->d_name, "mxy-curl-", 9) != 0) continue;
            snprintf(私有候选[私有数], sizeof(私有候选[0]), "%s/%s/run", libexec, e->d_name);
            if (access(私有候选[私有数], X_OK) != 0) continue;
            私有数++;
        }
        closedir(d);
    }
    for (int i = 0; i < 私有数; i++) 候选[n++] = 私有候选[i];
    snprintf(private_path, sizeof(private_path), "%s/libexec/mxy-curl-8.4.12/run", prefix);
    候选[n++] = private_path;
   候选[n++] = "/usr/bin/curl";
   候选[n++] = "/bin/curl";
   候选[n++] = "/data/data/com.termux/files/usr/bin/curl";
   候选[n++] = "/system/bin/curl";

    for (int i = 0; i < n; i++) {
        if (curl_能跑(候选[i])) {
            snprintf(选中的, sizeof(选中的), "%s", 候选[i]);
            return 选中的;
        }
    }
    选中的[0] = '\0';
    return 选中的;
}

char *strip_html_comments(const char *s) {
    if (!s) return str_dup("");
    StrBuf sb;
    sb_init(&sb);
    const char *p = s;
    while (*p) {
        const char *open = strstr(p, "<!--");
        if (!open) { sb_append(&sb, p); break; }
        sb_append_len(&sb, p, (size_t)(open - p));
        const char *close = strstr(open + 4, "-->");
        if (!close) break;                 /* 没闭合就当作后面全是注释 */
        p = close + 3;
    }
    return sb_take(&sb);
}

char *utf8_truncate_dup(const char *s, size_t max_bytes) {
    if (!s) return str_dup("");
    size_t n = strlen(s);
    if (n > max_bytes) n = utf8_safe_len(s, max_bytes);
    return str_dup_n(s, n);
}

char *str_replace_all(const char *s, const char *from, const char *to) {
    if (!s || !from || !*from) return str_dup(s ? s : "");
    StrBuf sb;
    sb_init(&sb);
    size_t flen = strlen(from);
    const char *p = s;
    const char *hit;
    while ((hit = strstr(p, from)) != NULL) {
        sb_append_len(&sb, p, (size_t)(hit - p));
        sb_append(&sb, to ? to : "");
        p = hit + flen;
    }
    sb_append(&sb, p);
    return sb_take(&sb);
}

/* ============================================================
 * 路径
 * ============================================================ */

char *path_join(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, a);
    size_t la = strlen(a);
    if (la > 0 && a[la - 1] != '/' && *b) sb_append_char(&sb, '/');
    sb_append(&sb, b);
    return sb_take(&sb);
}

char *path_expand_home(const char *p) {
    if (!p) return NULL;
    if (p[0] != '~') return str_dup(p);
    const char *home = getenv("HOME");
    if (!home) home = ".";
    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, home);
    sb_append(&sb, p + 1);
    return sb_take(&sb);
}

/* 目录存在、而且真的能写 */
static int 可写目录(const char *d) {
    return d && *d && dir_exists(d) && access(d, W_OK | X_OK) == 0;
}

/*
 * 临时文件路径。
 *
 * 以前写死 /tmp，在 Termux 里根本不存在这个目录，于是每次发消息都报
 * 「写临时文件失败」。现在按顺序试，第一个能写的就用：
 *
 *   $TMPDIR            Termux 默认就是 $PREFIX/tmp
 *   $PREFIX/tmp        Termux 前缀
 *   /tmp               普通 Linux、proot
 *   工作区/03-临时      上面都没有时，退到用户看得见的地方
 *   ~/.mxy/tmp         再退到自己家目录（会试着建）
 *   当前目录           最后的兜底
 *
 * 返回的字符串要 free。
 */
char *temp_file_path(const char *workspace, const char *name) {
    char dir[2048];
    const char *env;

    /* 1. 环境变量指定的临时目录 */
    env = getenv("TMPDIR");
    if (可写目录(env)) goto 选好了;

    /* 2. Termux 的 $PREFIX/tmp */
    env = getenv("PREFIX");
    if (env && *env) {
        snprintf(dir, sizeof(dir), "%s/tmp", env);
        if (可写目录(dir)) return path_join(dir, name);
    }

    /* 3. 传统 /tmp */
    if (可写目录("/tmp")) return path_join("/tmp", name);

    /* 4. 工作区的 03-临时（显式传进来才试） */
    if (workspace && *workspace) {
        snprintf(dir, sizeof(dir), "%s/03-临时", workspace);
        if (!可写目录(dir)) mkdir_p(dir);
        if (可写目录(dir)) return path_join(dir, name);
    }

    /* 5. 自己家目录下 */
    env = getenv("HOME");
    if (env && *env) {
        snprintf(dir, sizeof(dir), "%s/.mxy/tmp", env);
        if (!可写目录(dir)) mkdir_p(dir);
        if (可写目录(dir)) return path_join(dir, name);
    }

    /* 6. 当前目录 */
    return str_dup(name ? name : ".mxy_tmp");

选好了:
    return path_join(env, name);
}

int list_dir(const char *path, char ***out, int *count) {
    *out = NULL;
    *count = 0;
    DIR *d = opendir(path);
    if (!d) return -1;

    char **list = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (n >= cap) {
            cap = cap ? cap * 2 : 16;
            char **p = realloc(list, sizeof(char *) * (size_t)cap);
            if (!p) break;
            list = p;
        }
        list[n++] = str_dup(e->d_name);
    }
    closedir(d);
    *out = list;
    *count = n;
    return 0;
}

void free_list(char **list, int count) {
    if (!list) return;
    for (int i = 0; i < count; i++) free(list[i]);
    free(list);
}

/* ============================================================
 * 时间
 * ============================================================ */

void time_now_str(char *buf, size_t size) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, size, "%Y-%m-%d %H:%M:%S", &tm);
}

void time_now_compact(char *buf, size_t size) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, size, "%Y%m%d-%H%M%S", &tm);
}

/* 2026-12-08 周二 03:56 —— 附在每轮 user 消息前，省掉 AI 查时间的工具调用 */
char *time_now_short(void) {
    static const char *周[] = {"日", "一", "二", "三", "四", "五", "六"};
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char *out = malloc(64);
    if (!out) return str_dup("");
    snprintf(out, 64, "%04d-%02d-%02d 周%s %02d:%02d",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             周[tm.tm_wday % 7], tm.tm_hour, tm.tm_min);
    return out;
}

double time_now_epoch(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return (double)time(NULL);
    return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
}

/* ============================================================
 * 显示宽度
 * ============================================================ */

int utf8_char_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

/*
 * 看一个字符实际占几个字节：首字节说 3 字节，但后面必须跟着
 * 2 个续字节（10xxxxxx）。数据坏了或者字符串在半截结束，就只吃 1 字节，
 * 免得把后面的内容读越界。
 */
int utf8_next(const unsigned char *p) {
    if (!p || !*p) return 1;
    int n = utf8_char_len(*p);
    if (n <= 1) return 1;
    for (int i = 1; i < n; i++) {
        if (p[i] == '\0') return 1;
        if ((p[i] & 0xC0) != 0x80) return 1;
    }
    return n;
}

/*
 * 一个字符占几列：
 *   ASCII 1 列，中文/全角 2 列，组合符 0 列。
 * 这里用简化规则：UTF-8 多字节字符按 2 列算。
 * 对中日韩够用，对 emoji 会偏保守，但界面不会错位。
 */
size_t utf8_safe_len(const char *s, size_t max_bytes) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n <= max_bytes) return n;
    /* 往回退，直到不是续字节（10xxxxxx） */
    size_t k = max_bytes;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    return k;
}

int display_width(const char *s) {
    int w = 0;
    if (!s) return 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        /* 9.1.30：用 utf8_next 校验剩余字节，末尾被截断的汉字只吃 1 字节，不越界读 */
        int n = utf8_next(p);
        if (n == 1) {
            w += 1;
        } else if (n == 2) {
            /* 拉丁扩展、希腊、西里尔等：一般 1 列 */
            w += 1;
        } else {
            /*
             * 制表符/框线（U+2500–U+257F）和方块元素（U+2580–U+259F）
             * 在终端里占 1 列。按 2 列算会把整行框线算宽，导致右端被截掉。
             */
            unsigned cp = 0;
            if (n == 3) cp = ((unsigned)p[0] & 0x0F) << 12 | ((unsigned)p[1] & 0x3F) << 6 | (p[2] & 0x3F);
            else if (n == 4) cp = ((unsigned)p[0] & 0x07) << 18 | ((unsigned)p[1] & 0x3F) << 12 | ((unsigned)p[2] & 0x3F) << 6 | (p[3] & 0x3F);
            if ((cp >= 0x2500 && cp <= 0x25FF)) w += 1;
            else w += 2;   /* 中日韩、emoji 按 2 列 */
        }
        p += n;
    }
    return w;
}

/* ============================================================
 * 日志
 * ============================================================ */

void log_debug(const char *fmt, ...) {
    const char *on = getenv("MXY_DEBUG");
    if (!on || strcmp(on, "1") != 0) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* 把非法 UTF-8 字节换成 ?。合法的字符原样保留。 */
char *utf8_清洗(const char *in) {
    if (!in) return NULL;
    size_t len = strlen(in);
    char *out = malloc(len + 1);
    if (!out) return NULL;

    const unsigned char *p = (const unsigned char *)in;
    for (size_t i = 0; i < len; ) {
        unsigned char lead = p[i];
        int n = utf8_next(p + i);
        /* 排除过长编码、代理码点以及 U+10FFFF 以上的码点。 */
        if (n > 1 && (lead < 0xC2 || lead > 0xF4 ||
                      (lead == 0xE0 && p[i + 1] < 0xA0) ||
                      (lead == 0xED && p[i + 1] >= 0xA0) ||
                      (lead == 0xF0 && p[i + 1] < 0x90) ||
                      (lead == 0xF4 && p[i + 1] >= 0x90))) n = 1;
        if (n == 1) out[i] = lead < 0x80 ? (char)lead : '?';
        else memcpy(out + i, p + i, (size_t)n);
        i += (size_t)n;
    }
    out[len] = '\0';
    return out;
}


/* ============================================================
 * 9.1.31：命令展开 —— 危险判定 / 防注入闸 / 只读判定 共用的一套解析
 *
 * 起因（审查 9.1.30）：env rm -r -f / 、sudo -n rm -r -f / 、nohup / time /
 * exec / command / xargs -0 / find -exec / sh -c '…' / bash -c '…' / eval …
 * 这些「外面裹一层再干坏事」的写法，以前都能过危险清单和防注入闸。
 *
 * 做法：先规范化，再逐段剥掉透明包装词拿真正的命令；能确定里面还有一层
 * 命令（sh -c / eval / find -exec / xargs）就递归展开；遇上解析不了的写法
 * （$()、反引号、变量、less 的 ! 转义）把 *不确定 置 1 —— 认不出来不当安全。
 * ============================================================ */

static int 透明包装词(const char *p, size_t len) {
    static const char *词[] = {
        "env", "sudo", "nohup", "time", "exec", "command", "xargs",
        "builtin", "setsid", "nice", "ionice", "stdbuf", "timeout", NULL
    };
    for (int i = 0; 词[i]; i++)
        if (strlen(词[i]) == len && !strncmp(p, 词[i], len)) return 1;
    return 0;
}

/* 一个词的长度：到空白或 shell 分隔符为止 */
static size_t 命令词长(const char *p) {
    size_t n = 0;
    while (p[n] && p[n] != ' ' && p[n] != '\t' && p[n] != '\n' && p[n] != '\r' &&
           p[n] != ';' && p[n] != '&' && p[n] != '|') n++;
    return n;
}

static const char *跳过空白符(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

const char *命令剥包装段(const char *seg, int 宽容) {
    if (!seg) return NULL;
    const char *p = seg;
    for (int 层 = 0; 层 < 8; 层++) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' ||
               *p == '(' || *p == '{' || *p == '!') p++;
        if (!*p) return NULL;
        size_t len = 命令词长(p);
        if (len == 0 || len >= 64) return p;
        if (!透明包装词(p, len)) return p;

        int 是env = (len == 3 && !strncmp(p, "env", 3));
        int 是timeout = (len == 7 && !strncmp(p, "timeout", 7));
        const char *q = 跳过空白符(p + len);

        while (*q == '-') {
            size_t flen = 命令词长(q);
            if (flen < 2) return NULL;
            if (!宽容 && !(flen == 2 && (q[1] == 'i' || q[1] == 'n'))) return NULL;
            q = 跳过空白符(q + flen);
        }
        for (;;) {
            if (!*q) break;
            size_t tlen = 命令词长(q);
            if (!宽容 && 是env && memchr(q, '=', tlen) && q[0] != '=' && q[0] != '/')
                return NULL;              /* env FOO=1 rm … 认不出来，当非只读 */
            if (宽容 && 是env && memchr(q, '=', tlen) && q[0] != '=' && q[0] != '/') {
                q = 跳过空白符(q + tlen);
                continue;
            }
            if (宽容 && 是timeout && tlen && isdigit((unsigned char)q[0])) {
                q = 跳过空白符(q + tlen);
                continue;
            }
            break;
        }
        if (!*q) return p;                /* 只有包装词自己，没有后面的命令 */
        p = q;
    }
    return NULL;
}

/* 取一段里的下一个词（去掉引号），*pp 前进；没有词返回 NULL */
static char *取命令词(const char **pp) {
    const char *p = 跳过空白符(*pp);
    if (!*p) { *pp = p; return NULL; }
    StrBuf sb;
    sb_init(&sb);
    char 引号 = 0;
    while (*p) {
        char c = *p;
        if (引号) {
            if (c == 引号) { 引号 = 0; p++; continue; }
            if (c == '\\' && 引号 == '"' && p[1]) { p++; sb_append_char(&sb, *p++); continue; }
            sb_append_char(&sb, c);
            p++;
            continue;
        }
        if (c == '\'' || c == '"') { 引号 = c; p++; continue; }
        if (c == '\\' && p[1]) { p++; sb_append_char(&sb, *p++); continue; }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';' ||
            c == '|' || c == '&') break;
        sb_append_char(&sb, c);
        p++;
    }
    *pp = p;
    return sb_take(&sb);
}

/* 去掉引号、内容留着：rm '-rf' / → rm -rf / */
static char *去引号串(const char *s) {
    StrBuf sb;
    sb_init(&sb);
    for (const char *p = s ? s : ""; *p; p++)
        if (*p != '\'' && *p != '"') sb_append_char(&sb, *p);
    return sb_take(&sb);
}

/* sh / bash / /bin/sh 这类外壳 */
static int 是外壳词(const char *w) {
    static const char *词[] = {"sh", "bash", "zsh", "dash", "ash", "ksh", "mksh", NULL};
    const char *b = w;
    for (const char *p = w; *p; p++)
        if (*p == '/') b = p + 1;
    for (int i = 0; 词[i]; i++)
        if (!strcmp(b, 词[i])) return 1;
    return 0;
}

static void 展开串(StrBuf *out, const char *cmd, int 深度, int *不确定);

/* 展开一段命令（已经按 ; | & 换行切好的） */
static void 展开段(StrBuf *out, const char *seg, int 深度, int *不确定) {
    const char *p = seg;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' ||
           *p == '(' || *p == '{' || *p == '!') p++;
    if (!*p) return;
    if (strstr(seg, "$(") || strchr(seg, '`') || strstr(seg, "${")) {
        if (不确定) *不确定 = 1;
    }
    const char *真 = 命令剥包装段(seg, 1);
    if (!真 || !*真) { if (不确定) *不确定 = 1; return; }
    sb_append(out, 真);
    sb_append_char(out, '\n');
    if (深度 >= 4) return;

    const char *q = 真;
    char *首 = 取命令词(&q);
    if (!首) return;

    if (是外壳词(首)) {
        for (;;) {
            char *t = 取命令词(&q);
            if (!t) break;
            int 带c = (t[0] == '-' && t[1] != '-' && strchr(t + 1, 'c') != NULL);
            free(t);
            if (带c) {
                char *内 = 取命令词(&q);
                if (内) { 展开串(out, 内, 深度 + 1, 不确定); free(内); }
                break;
            }
        }
    } else if (!strcmp(首, "eval")) {
        char *内 = 去引号串(q);
        if (*内) 展开串(out, 内, 深度 + 1, 不确定);
        free(内);
    } else if (!strcmp(首, "find")) {
        for (;;) {
            char *t = 取命令词(&q);
            if (!t) break;
            int 是exec = (!strcmp(t, "-exec") || !strcmp(t, "-execdir"));
            free(t);
            if (!是exec) continue;
            StrBuf 内;
            sb_init(&内);
            for (;;) {
                const char *前 = q;
                char *a = 取命令词(&q);
                if (!a) break;
                if (!strcmp(a, ";") || !strcmp(a, "+")) { free(a); break; }
                if (内.len) sb_append_char(&内, ' ');
                sb_append(&内, a);
                free(a);
                if (q == 前) break;
            }
            if (内.len) 展开串(out, 内.data, 深度 + 1, 不确定);
            sb_free(&内);
        }
    } else if (!strcmp(首, "less") || !strcmp(首, "more")) {
        /* less +!rm … / :!sh 这类 shell 转义：解析不了，按危险算 */
        if (strchr(seg, '!')) { if (不确定) *不确定 = 1; }
    }
    free(首);
}

/* 规范化 → 逐段展开（深度受限，避免自引用死循环） */
static void 展开串(StrBuf *out, const char *cmd, int 深度, int *不确定) {
    char *norm = 命令规范化(cmd);
    const char *base = (norm && *norm) ? norm : cmd;
    if (!base || !*base) { free(norm); return; }
    sb_append(out, base);
    sb_append_char(out, '\n');
    if (深度 < 4) {
        char *copy = str_dup(base);
        if (copy) {
            char *seg = copy;
            for (;;) {
                char *nxt = NULL;
                for (char *q = seg; *q; q++) {
                    if (*q == ';' || *q == '\n' || *q == '|' || *q == '&') {
                        *q = '\0';
                        nxt = q + 1;
                        break;
                    }
                }
                展开段(out, seg, 深度 + 1, 不确定);
                if (!nxt) break;
                seg = nxt;
            }
            free(copy);
        }
    }
    free(norm);
}

char *命令展开(const char *cmd, int *不确定) {
    if (不确定) *不确定 = 0;
    if (!cmd || !*cmd) return str_dup("");
    StrBuf out;
    sb_init(&out);
    展开串(&out, cmd, 0, 不确定);
    /* 引号拆字的写法（r''m -rf /、rm '-rf' /）：去引号再规范化补一行 */
    char *去 = 去引号串(cmd);
    if (去 && *去) {
        char *norm = 命令规范化(去);
        if (norm && *norm && !(out.data && strstr(out.data, norm))) {
            sb_append(&out, norm);
            sb_append_char(&out, '\n');
        }
        free(norm);
    }
    free(去);
    return sb_take(&out);
}

/* 9.1.32：MXY_KERNEL_UNLOCK 统一判定。
 * 只认明确的「开」：1 / on / true / yes / 开（不分大小写）。
 * 空串、"0"、"off"、"no"、别的任何值（连 "2" 也算）一律不放行 ——
 * 老实现用 getenv()!=NULL 判，随手设个空值就把内核保护全关了。 */
int kernel_unlock_env(void) {
    const char *v = getenv("MXY_KERNEL_UNLOCK");
    if (!v) return 0;
    while (*v == ' ' || *v == '\t') v++;
    char buf[16];
    size_t n = 0;
    while (*v && *v != ' ' && *v != '\t' && n < sizeof(buf) - 1) buf[n++] = *v++;
    buf[n] = '\0';
    while (*v == ' ' || *v == '\t') v++;
    if (*v) return 0;   /* 后面还跟着别的词，不认 */
    return str_ieq(buf, "1") || str_ieq(buf, "on") || str_ieq(buf, "true") ||
           str_ieq(buf, "yes") || !strcmp(buf, "开");
}
