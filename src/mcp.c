/*
 * mcp.c —— MCP 客户端实现
 *
 * 用 curl 发 POST，body 写临时文件，避免命令行转义问题。
 * 本文件主要函数：
 *   mcp_list_tools 拿 MCP 服务器的工具表
 *   mcp_call_tool  调一个 MCP 工具
 *   rpc            发一条 JSON-RPC
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mcp.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#define MCP_PROTOCOL "2025-03-26"

#define MCP_MAX_RESPONSE (8u * 1024 * 1024)
#define MCP_MAX_PAGES 128

typedef struct {
    char *url;
    char *id;
    unsigned next_id;
    size_t response_bytes;
    int ready;
} Session;

/* 工具包最多 64 个。每个端点只接收自己在 initialize 时返回的会话头。 */
static Session sessions[64];
static unsigned next_slot;

static void reset_session(Session *s) {
    free(s->id);
    s->id = NULL;
    s->ready = 0;
    s->next_id = 0;
}

void mcp_clear_sessions(void) {
    for (size_t i = 0; i < 64; i++) {
        reset_session(&sessions[i]);
        free(sessions[i].url);
        sessions[i].url = NULL;
    }
    next_slot = 0;
}

static Session *session_for(const char *url) {
    for (size_t i = 0; i < 64; i++) {
        if (sessions[i].url && !strcmp(sessions[i].url, url)) return &sessions[i];
    }
    Session *s = &sessions[next_slot++ % 64];
    reset_session(s);
    free(s->url);
    s->url = str_dup(url);
    return s;
}

static char *take_line(char **p) {
    char *start = *p;
    char *end = strpbrk(start, "\r\n");
    if (!end) return NULL;
    char *next = end + 1;
    if (*end == '\r' && *next == '\n') next++;
    *end = '\0';
    *p = next;
    return start;
}

static int matching_response(cJSON *obj, cJSON *id) {
    cJSON *version = cJSON_GetObjectItemCaseSensitive(obj, "jsonrpc");
    cJSON *got = cJSON_GetObjectItemCaseSensitive(obj, "id");
    cJSON *result = cJSON_GetObjectItemCaseSensitive(obj, "result");
    cJSON *error = cJSON_GetObjectItemCaseSensitive(obj, "error");
    return cJSON_IsString(version) && !strcmp(version->valuestring, "2.0") &&
           cJSON_IsNumber(got) && got->valuedouble == id->valuedouble &&
           !cJSON_GetObjectItemCaseSensitive(obj, "method") &&
           ((result && !error) || (!result && cJSON_IsObject(error)));
}

static cJSON *sse_response(char *p, cJSON *id) {
    StrBuf data = {0};
    cJSON *reply = NULL;
    char *line;
    while ((line = take_line(&p))) {
        if (!*line && data.len) {
            reply = cJSON_ParseWithOpts(data.data, NULL, 1);
            if (matching_response(reply, id)) break;
            cJSON_Delete(reply);
            reply = NULL;
            sb_clear(&data);
        } else if (!strncmp(line, "data:", 5)) {
            char *value = line + 5;
            if (*value == ' ') value++;
            sb_append(&data, value);
            sb_append_char(&data, '\n');
        }
    }
    sb_free(&data);
    return reply;
}

/* curl --include 将状态、头、正文写到同一个有大小上限的管道。 */
static cJSON *parse_http(Session *s, char *p, cJSON *id, int initializing,
                         char *err, size_t errlen) {
    int status = 0;
    char *type = NULL, *session_id = NULL;
    char *line;
    do {
        line = take_line(&p);
        if (!line || strncmp(line, "HTTP/", 5)) goto invalid;
        char *code = strchr(line + 5, ' ');
        if (!code || strspn(++code, "0123456789") != 3 || (code[3] && code[3] != ' ')) goto invalid;
        status = atoi(code);
        type = session_id = NULL;
        while ((line = take_line(&p)) && *line) {
            char *colon = strchr(line, ':');
            if (!colon) goto invalid;
            *colon++ = '\0';
            char *value = str_trim_inplace(colon);
            if (!strcasecmp(line, "Content-Type")) type = value;
            if (!strcasecmp(line, "Mcp-Session-Id")) session_id = value;
        }
        if (!line) goto invalid;
    } while (status >= 100 && status < 200);

    if (status < 200 || status >= 300) {
        if (err) snprintf(err, errlen, "HTTP %d", status);
        return NULL;
    }
    if (!id) {
        if (!*p) return cJSON_CreateObject(); /* notifications/initialized */
        goto invalid;
    }
    if (!type) goto invalid;
    char *parameter = strchr(type, ';');
    if (parameter) *parameter = '\0';
    type = str_trim_inplace(type);
    cJSON *reply = NULL;
    if (!strcasecmp(type, "application/json")) reply = cJSON_ParseWithOpts(p, NULL, 1);
    else if (!strcasecmp(type, "text/event-stream")) reply = sse_response(p, id);
    if (!matching_response(reply, id)) {
        cJSON_Delete(reply);
        goto invalid;
    }
    if (initializing && session_id) {
        if (!*session_id) { cJSON_Delete(reply); goto invalid; }
        for (const unsigned char *c = (const unsigned char *)session_id; *c; c++) {
            if (*c < 0x21 || *c > 0x7e) { cJSON_Delete(reply); goto invalid; }
        }
        s->id = str_dup(session_id);
        if (!s->id) { cJSON_Delete(reply); goto invalid; }
    }
    return reply;
invalid:
    if (err) snprintf(err, errlen, "MCP 响应类型、格式或请求 ID 无效");
    return NULL;
}

static cJSON *rpc(Session *s, int timeout, cJSON *body, char *err, size_t errlen) {
    const char *curl = find_curl(NULL);
    char *json = cJSON_PrintUnformatted(body);
    char *path = temp_file_path(NULL, ".mxy_mcp_XXXXXX");
    int fd = path ? mkstemp(path) : -1;
    int created = fd >= 0;
    cJSON *reply = NULL;
    StrBuf cmd = {0}, out = {0};
    if (err) snprintf(err, errlen, "无法发送 MCP 请求");
    if (!curl || !*curl || !json || !created) goto done;
    FILE *payload = fdopen(fd, "w");
    if (!payload) { close(fd); goto done; }
    int written = fputs(json, payload);
    if (fclose(payload) || written < 0) goto done;

    char *qcurl = sh_quote(curl), *qpath = sh_quote(path), *qurl = sh_quote(s->url);
    sb_printf(&cmd, "%s -q --silent --include --suppress-connect-headers --globoff "
              "--proto '=http,https' --max-time %d --header 'Content-Type: application/json' "
              "--header 'Accept: application/json, text/event-stream' --data-binary @%s --url %s",
              qcurl, timeout > 0 ? timeout : 30, qpath, qurl);
    free(qcurl); free(qpath); free(qurl);
    cJSON *method = cJSON_GetObjectItemCaseSensitive(body, "method");
    int initializing = cJSON_IsString(method) && !strcmp(method->valuestring, "initialize");
    if (!initializing) sb_append(&cmd, " --header 'MCP-Protocol-Version: " MCP_PROTOCOL "'");
    if (s->id) {
        char *quoted = sh_quote(s->id);
        sb_printf(&cmd, " --header 'Mcp-Session-Id: '%s", quoted);
        free(quoted);
    }
    FILE *fp = popen(cmd.data, "r");
    if (!fp) goto done;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp))) {
        if (out.len + n > MCP_MAX_RESPONSE || memchr(buf, 0, n)) break;
        sb_append_len(&out, buf, n);
    }
    int invalid = n != 0 || ferror(fp);
    int status = pclose(fp);
    if (invalid || status == -1 || !WIFEXITED(status) || WEXITSTATUS(status)) {
        if (err) snprintf(err, errlen, "MCP 传输失败（curl %d）",
                          status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        goto done;
    }
    s->response_bytes = out.len;
    if (out.len) reply = parse_http(s, out.data, cJSON_GetObjectItemCaseSensitive(body, "id"),
                                    initializing, err, errlen);
done:
    if (!reply) reset_session(s);
    else if (err && errlen) err[0] = '\0';
    sb_free(&cmd); sb_free(&out);
    if (created) unlink(path);
    free(path); free(json);
    return reply;
}

static int 握手(Session *s, int timeout, char *err, size_t errlen) {
    if (s->ready) return 0;
    reset_session(s);
    cJSON *init = cJSON_CreateObject();
    cJSON_AddStringToObject(init, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(init, "id", ++s->next_id);
    cJSON_AddStringToObject(init, "method", "initialize");

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "protocolVersion", MCP_PROTOCOL);

    cJSON *caps = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "capabilities", caps);

    cJSON *ci = cJSON_CreateObject();
    cJSON_AddStringToObject(ci, "name", "mxy");
    cJSON_AddStringToObject(ci, "version", "1.0");
    cJSON_AddItemToObject(params, "clientInfo", ci);

    cJSON_AddItemToObject(init, "params", params);

    cJSON *res = rpc(s, timeout, init, err, errlen);
    cJSON_Delete(init);
    if (!res) return -1;
    cJSON *result = cJSON_GetObjectItemCaseSensitive(res, "result");
    cJSON *version = cJSON_GetObjectItemCaseSensitive(result, "protocolVersion");
    int ok = cJSON_IsString(version) && !strcmp(version->valuestring, MCP_PROTOCOL);
    cJSON_Delete(res);
    if (!ok) {
        reset_session(s);
        if (err) snprintf(err, errlen, "握手失败或服务端协议版本不兼容");
        return -1;
    }

    /* notifications/initialized（无 id） */
    cJSON *note = cJSON_CreateObject();
    cJSON_AddStringToObject(note, "jsonrpc", "2.0");
    cJSON_AddStringToObject(note, "method", "notifications/initialized");
    cJSON *r2 = rpc(s, timeout, note, err, errlen);
    cJSON_Delete(note);
    if (!r2) return -1;
    cJSON_Delete(r2);
    s->ready = 1;
    return 0;
}

/* ============================================================
 * 列工具
 * ============================================================ */

cJSON *mcp_list_tools(const char *url, int timeout, char *err, size_t errlen) {
    if (!url || !*url) {
        if (err) snprintf(err, errlen, "地址为空");
        return NULL;
    }
    if (err && errlen) err[0] = '\0';
    Session *s = session_for(url);
    if (握手(s, timeout, err, errlen) != 0) return NULL;

    cJSON *all = cJSON_CreateArray();
    cJSON *req = cJSON_CreateObject();
    cJSON *params = cJSON_AddObjectToObject(req, "params");
    cJSON *cursors = cJSON_CreateArray();
    cJSON *res = NULL;
    size_t total = 0;
    if (!all || !params || !cursors || !cJSON_AddStringToObject(req, "jsonrpc", "2.0") ||
        !cJSON_AddStringToObject(req, "method", "tools/list")) goto fail;

    for (int page = 0; page < MCP_MAX_PAGES; page++) {
        cJSON_DeleteItemFromObjectCaseSensitive(req, "id");
        if (!cJSON_AddNumberToObject(req, "id", ++s->next_id)) goto fail;
        res = rpc(s, timeout, req, err, errlen);
        if (!res) goto fail;
        total += s->response_bytes;
        if (total > MCP_MAX_RESPONSE) goto fail;
        cJSON *result = cJSON_GetObjectItemCaseSensitive(res, "result");
        cJSON *tools = cJSON_GetObjectItemCaseSensitive(result, "tools");
        if (!cJSON_IsArray(tools)) {
            cJSON *e = cJSON_GetObjectItemCaseSensitive(res, "error");
            cJSON *m = cJSON_GetObjectItemCaseSensitive(e, "message");
            if (err && cJSON_IsString(m)) snprintf(err, errlen, "%s", m->valuestring);
            goto fail;
        }
        while (tools->child) {
            cJSON *tool = cJSON_DetachItemViaPointer(tools, tools->child);
            cJSON_AddItemToArray(all, tool);
        }
        cJSON *next = cJSON_GetObjectItemCaseSensitive(result, "nextCursor");
        if (!next || cJSON_IsNull(next)) {
            cJSON_Delete(res); cJSON_Delete(req); cJSON_Delete(cursors);
            return all;
        }
        if (!cJSON_IsString(next)) goto fail;
        cJSON *previous;
        cJSON_ArrayForEach(previous, cursors) {
            if (!strcmp(previous->valuestring, next->valuestring)) goto fail;
        }
        cJSON_DeleteItemFromObjectCaseSensitive(params, "cursor");
        if (!cJSON_AddStringToObject(params, "cursor", next->valuestring)) goto fail;
        cJSON_AddItemToArray(cursors, cJSON_DetachItemViaPointer(result, next));
        cJSON_Delete(res); res = NULL;
    }
fail:
    if (err && errlen && !*err) snprintf(err, errlen, "工具列表或分页游标无效，或超出上限");
    cJSON_Delete(res); cJSON_Delete(all); cJSON_Delete(req); cJSON_Delete(cursors);
    return NULL;
}

/* ============================================================
 * 参数补全
 * ============================================================ */

/* 从 description 里猜推荐值（MT 的 schema 不写 default，但说明里有） */
static int 猜默认值(cJSON *prop) {
    cJSON *d = cJSON_GetObjectItem(prop, "description");
    if (!cJSON_IsString(d)) return -1;
    const char *s = d->valuestring;

    const char *keys[] = {
        "recommended value is ",
        "pass ", "use ",
    };
    for (int k = 0; k < 3; k++) {
        const char *p = strstr(s, keys[k]);
        if (!p) continue;
        p += strlen(keys[k]);
        while (*p == ' ') p++;
        if (*p >= '0' && *p <= '9') {
            return atoi(p);
        }
    }
    return -1;
}

static void 补全参数(cJSON *schema, cJSON *args) {
    if (!cJSON_IsObject(schema) || !cJSON_IsObject(args)) return;

    cJSON *required = cJSON_GetObjectItem(schema, "required");
    cJSON *props = cJSON_GetObjectItem(schema, "properties");
    if (!cJSON_IsArray(required)) return;

    cJSON *key = NULL;
    cJSON_ArrayForEach(key, required) {
        if (!cJSON_IsString(key) || !key->valuestring) continue;
        if (cJSON_GetObjectItem(args, key->valuestring)) continue;

        cJSON *prop = cJSON_IsObject(props) ? cJSON_GetObjectItem(props, key->valuestring) : NULL;
        cJSON *type = prop ? cJSON_GetObjectItem(prop, "type") : NULL;
        const char *ts = cJSON_IsString(type) ? type->valuestring : "string";

        if (!strcmp(ts, "boolean")) {
            cJSON_AddBoolToObject(args, key->valuestring, 0);
        } else if (!strcmp(ts, "integer") || !strcmp(ts, "number")) {
            int v = prop ? 猜默认值(prop) : -1;
            if (v < 0) v = 0;
            cJSON_AddNumberToObject(args, key->valuestring, v);
        } else if (!strcmp(ts, "array")) {
            cJSON_AddItemToObject(args, key->valuestring, cJSON_CreateArray());
        } else if (!strcmp(ts, "object")) {
            cJSON_AddItemToObject(args, key->valuestring, cJSON_CreateObject());
        } else {
            cJSON_AddStringToObject(args, key->valuestring, "");
        }
    }
}

/* ============================================================
 * 调工具
 * ============================================================ */

static char *提取文本(cJSON *result) {
    StrBuf sb;
    sb_init(&sb);

    cJSON *content = cJSON_GetObjectItem(result, "content");
    if (cJSON_IsArray(content)) {
        cJSON *seg = NULL;
        cJSON_ArrayForEach(seg, content) {
            cJSON *type = cJSON_GetObjectItem(seg, "type");
            if (cJSON_IsString(type) && !strcmp(type->valuestring, "text")) {
                cJSON *t = cJSON_GetObjectItem(seg, "text");
                if (cJSON_IsString(t)) {
                    if (sb.len) sb_append(&sb, "\n");
                    sb_append(&sb, t->valuestring);
                }
            }
        }
    }

    if (sb.len == 0) {
        cJSON *sc = cJSON_GetObjectItem(result, "structuredContent");
        if (sc) {
            char *j = cJSON_PrintUnformatted(sc);
            if (j) { sb_append(&sb, j); free(j); }
        }
    }

    if (sb.len == 0) sb_append(&sb, "（无返回内容）");

    /* 截断 */
    if (sb.len > 30000) {
        sb.len = utf8_safe_len(sb.data, 30000);
        sb.data[sb.len] = '\0';
        sb_append(&sb, "\n...（已截断）");
    }

    return sb_take(&sb);
}

char *mcp_call_tool_status(const char *url, int timeout, const char *name,
                           cJSON *args, cJSON *schema, int *transport_failed) {
    if (transport_failed) *transport_failed = 0;
    if (!url || !*url || !name) return str_dup("MCP 参数不全");

    Session *s = session_for(url);
    char err[512] = {0};
    if (握手(s, timeout, err, sizeof(err)) != 0) {
        if (transport_failed) *transport_failed = 1;
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "连不上 MCP（%s）。检查服务是否在运行。", err);
        return sb_take(&sb);
    }

    cJSON *use_args = args ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
    if (!use_args) use_args = cJSON_CreateObject();
    if (schema) 补全参数(schema, use_args);

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(req, "id", ++s->next_id);
    cJSON_AddStringToObject(req, "method", "tools/call");

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", name);
    cJSON_AddItemToObject(params, "arguments", use_args);
    cJSON_AddItemToObject(req, "params", params);

    cJSON *res = rpc(s, timeout, req, err, sizeof(err));
    cJSON_Delete(req);
    if (!res) {
        if (transport_failed) *transport_failed = 1;
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "调用失败：%s", err);
        return sb_take(&sb);
    }

    char *out = NULL;
    cJSON *error = cJSON_GetObjectItem(res, "error");
    if (cJSON_IsObject(error)) {
        cJSON *m = cJSON_GetObjectItem(error, "message");
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "[MCP 错误] %s", cJSON_IsString(m) ? m->valuestring : "未知");
        out = sb_take(&sb);
    } else {
        cJSON *result = cJSON_GetObjectItem(res, "result");
        if (cJSON_IsObject(result)) {
            out = 提取文本(result);
            cJSON *iserr = cJSON_GetObjectItem(result, "isError");
            if (cJSON_IsTrue(iserr)) {
                StrBuf sb;
                sb_init(&sb);
                sb_printf(&sb, "[MCP 返回错误]\n%s", out);
                free(out);
                out = sb_take(&sb);
            }
        } else {
            out = str_dup("MCP 没有返回结果");
        }
    }

    cJSON_Delete(res);
    return out;
}

char *mcp_call_tool(const char *url, int timeout, const char *name, cJSON *args, cJSON *schema) {
    return mcp_call_tool_status(url, timeout, name, args, schema, NULL);
}
