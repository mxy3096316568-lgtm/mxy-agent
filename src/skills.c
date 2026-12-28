/*
 * skills.c —— Skill 读取实现
 * 本文件主要函数：
 *   skills_read_all   读出全部 skill 正文
 *   skills_list_text  拼 Skill 索引
 *   skills_read_index 读索引段
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "skills.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SKILL_TOTAL_MAX 12000
#define SKILL_HEADER_MAX 4096

/* 只在完整的 HTML 注释中识别「描述:」或「描述：」。 */
static char *skill_description(char *text, char **end) {
    char *start;
    while ((start = strstr(text, "<!--"))) {
        char *p = start + 4;
        char *close = strstr(p, "-->");
        if (!close) break;
        text = close + 3;
        while (p < close && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "描述", strlen("描述"))) continue;
        p += strlen("描述");
        while (p < close && isspace((unsigned char)*p)) p++;
        if (*p == ':') p++;
        else if (strncmp(p, "：", strlen("：")) == 0) p += strlen("：");
        else continue;
        *end = close;
        return p;
    }
    return NULL;
}

static int 排序名字(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

char *skills_read_all(const Config *cfg) {
    char *dir = path_join(cfg->workspace, "skills");
    char **names = NULL;
    int n = 0;
    if (list_dir(dir, &names, &n) != 0) {
        free(dir);
        return str_dup("");
    }
    if (n > 1) qsort(names, (size_t)n, sizeof(char *), 排序名字);

    StrBuf sb;
    sb_init(&sb);

    for (int i = 0; i < n; i++) {
        if (!str_ends(names[i], ".md")) continue;

        char *full = path_join(dir, names[i]);
        int too_long = 0;
        size_t remaining = SKILL_TOTAL_MAX - sb.len;
        char *content = full ? read_file_limited(full, remaining, NULL, &too_long) : NULL;
        free(full);
        if (!content) continue;

        char *t = str_trim_inplace(content);
        char *end = NULL;
        /* 正文只剥离开头的描述注释。 */
        if (str_starts(t, "<!--") && skill_description(t, &end) && end == strstr(t, "-->"))
            t = str_trim_inplace(end + 3);
        size_t name_len = strlen(names[i]) - strlen(".md");
        if (too_long || name_len + strlen(t) + sizeof("### Skill: \n\n\n") - 1 > remaining) {
            sb_append(&sb, "（还有更多 Skill 未加载，已超出长度上限）\n");
            free(content);
            break;
        }
        if (!*t) { free(content); continue; }
        sb_printf(&sb, "### Skill: %.*s\n%s\n\n", (int)name_len, names[i], t);
        free(content);
    }

    free_list(names, n);
    free(dir);
    return sb_take(&sb);
}

char *skills_list_text(const Config *cfg) {
    char *dir = path_join(cfg->workspace, "skills");
    char **names = NULL;
    int n = 0;
    list_dir(dir, &names, &n);
    if (n > 1) qsort(names, (size_t)n, sizeof(char *), 排序名字);

    StrBuf sb;
    sb_init(&sb);

    int 有 = 0;
    for (int i = 0; i < n; i++) {
        if (!str_ends(names[i], ".md")) continue;
        sb_printf(&sb, "  · %s\n", names[i]);
        有++;
    }

    StrBuf out;
    sb_init(&out);
    if (有 == 0) sb_append(&out, "还没有 Skill");
    else {
        sb_printf(&out, "Skill（%d 个）：\n", 有);
        sb_append(&out, sb.data);
    }
    sb_free(&sb);
    free_list(names, n);
    free(dir);
    return sb_take(&out);
}

/* ============================================================
 * 索引：只给名字 + 一句话，正文按需读
 * ============================================================ */

char *skills_read_index(const Config *cfg) {
    char *dir = path_join(cfg->workspace, "skills");
    char **names = NULL;
    int n = 0;
    if (list_dir(dir, &names, &n) != 0) { free(dir); return str_dup(""); }
    if (n > 1) qsort(names, (size_t)n, sizeof(char *), 排序名字);

    StrBuf sb;
    sb_init(&sb);
    int 有 = 0;

    for (int i = 0; i < n; i++) {
        if (!str_ends(names[i], ".md")) continue;

        char *full = path_join(dir, names[i]);
        char *content = full ? read_file_limited(full, SKILL_HEADER_MAX, NULL, NULL) : NULL;
        free(full);
        if (!content) continue;

        char *end = NULL;
        char *desc = skill_description(content, &end);
        if (desc) {
            *end = '\0';
            str_trim_inplace(desc);
            desc[utf8_safe_len(desc, 199)] = '\0';
        }
        size_t name_len = strlen(names[i]) - strlen(".md");
        sb_printf(&sb, "- %.*s：%s（正文在 skills/%s，需要时读）\n",
                  (int)name_len, names[i], desc && *desc ? desc : "（没写描述）", names[i]);
        free(content);
        有++;
    }

    free_list(names, n);
    free(dir);

    if (!有) return str_dup("");

    StrBuf out;
    sb_init(&out);
    sb_append(&out, "## Skill 索引\n\n");
    sb_append(&out, "要用哪个 Skill，先读它的正文：\n\n");
    sb_append(&out, sb.data);
    sb_free(&sb);
    return sb_take(&out);
}
