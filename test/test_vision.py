#!/usr/bin/env python3
"""Offline check: /img attaches a real PNG, request body carries image_url, history reloads."""
import base64
import hashlib
import json
import os
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def png(size=1, color=(200, 30, 90)):
    raw = b''.join(b'\x00' + bytes(color) * size for _ in range(size))
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def main():
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    src = ROOT / 'src'
    with tempfile.TemporaryDirectory(prefix='mxy-vision-') as folder:
        t = Path(folder)
        ws = t / 'ws'
        (ws / '配置').mkdir(parents=True)
        (ws / '.会话').mkdir()
        image = t / 'shot.png'
        image.write_bytes(png())
        caught = t / 'body.json'

        # A fake curl that records the request body it was asked to send.
        fake = t / 'curl'
        fake.write_text(
            '#!/bin/sh\n'
            'for a in "$@"; do case "$a" in @*) cp "${a#@}" "$MXY_BODY";; esac; done\n'
            'printf \'data: {"choices":[{"index":0,"delta":{"content":"saw image"}}]}\\n\\n\'\n'
            'printf \'data: {"choices":[],"usage":{"prompt_tokens":10,"completion_tokens":2,"prompt_tokens_details":{"cached_tokens":0}}}\\n\\ndata: [DONE]\\n\'\n'
            'printf "\\nHTTP_CODE:200\\n"\n')
        fake.chmod(0o700)
        (ws / '配置/config.txt').write_text(
            f'WORKSPACE={ws}\nAPI_KEY=offline\nENDPOINT=https://offline.invalid/v1/chat/completions\n'
            f'MODEL=vl-fixture\nCURL={fake}\nAUTO_TITLE=off\nVISION=on\n')

        probe = t / 'probe'
        sources = [p for p in sorted(src.glob('*.c')) if p.name != 'main.c']
        subprocess.run([cc, '-std=c11', '-O1', '-I', str(src), '-o', probe,
                        '-x', 'c', '-', *sources, '-lm'],
                       input=f'''
#include "core.h"
#include "commands.h"
#include "tools.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {{
    assert(argc == 3);
    Config cfg; config_init(&cfg);
    assert(config_load(&cfg, argv[1]) == 0);
    assert(cfg.vision == 1);
    commands_load(&cfg);
    assert(commands_is_command("/img"));
    assert(commands_find("img") != NULL);
    Session *s = session_new(&cfg, (SessionCallbacks){{0}});
    assert(s);
    char err[256];
    assert(session_attach_image(s, argv[2], err, sizeof err) == 0);
    assert(cJSON_GetArraySize(s->待发图片) == 2);   /* 图片 + 紧跟的路径文字 */
    assert(session_send(s, "这张图里是什么") == 0);
    assert(s->待发图片 == NULL);
    /* History keeps text and the image part; reload reproduces it. */
    cJSON *last = cJSON_GetArrayItem(s->messages, cJSON_GetArraySize(s->messages) - 2);
    cJSON *content = cJSON_GetObjectItem(last, "content");
    /* 9.1.14：图只在收到它那一轮真发出去；一轮结束后 折叠全部图() 把它折成
       带原图路径的文字占位（base64 不再留在历史里）。所以这里断言
       「只剩文字分片，且占位文字带着原图路径」。
       发出去那一轮真实的 image_url 由下面的 body 断言盯着。 */
    assert(cJSON_IsArray(content) && cJSON_GetArraySize(content) == 2);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(content, 0), "type")), "text"));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(content, 1), "type")), "text"));
    {{
        char *folded = message_text(last);
        assert(strstr(folded, "图已看过") && strstr(folded, argv[2]));
        free(folded);
    }}
    char *shown = message_text(last);
    assert(strstr(shown, "这张图里是什么"));
    free(shown);
    char sid[sizeof(s->sid)];
    snprintf(sid, sizeof sid, "%s", s->sid);
    assert(session_load(s, sid) == 0);
    cJSON *again = cJSON_GetArrayItem(s->messages, cJSON_GetArraySize(s->messages) - 2);
    assert(cJSON_IsArray(cJSON_GetObjectItem(again, "content")));
    /* Guards: vision off, unknown format, oversize. */
    s->cfg->vision = 0;
    assert(session_attach_image(s, argv[2], err, sizeof err) != 0 && strstr(err, "VISION"));
    s->cfg->vision = 1;
    assert(session_attach_image(s, argv[1], err, sizeof err) != 0);
    /* 9.1.32：不写死 /sdcard/MXY —— 临时目录下造一个不存在的路径就行 */
    {{
        char missing[512];
        const char *td = getenv("TMPDIR");
        if (!td || !*td) td = "/tmp";
        snprintf(missing, sizeof missing, "%s/mxy-不存在的图片.png", td);
        assert(session_attach_image(s, missing, err, sizeof err) != 0);
    }}
    session_free(s); config_free(&cfg);
    puts("vision probe ok");
    return 0;
}}
'''.encode(), check=True)

        env = dict(os.environ, MXY_CONFIG=str(ws / '配置/config.txt'), HOME=str(t), TMPDIR=str(t),
                   MXY_BODY=str(caught), NO_PROXY='127.0.0.1', no_proxy='127.0.0.1')
        subprocess.run([probe, str(ws / '配置/config.txt'), str(image)], env=env, check=True, timeout=60)

        body = json.loads(caught.read_text())
        parts = body['messages'][-1]['content']
        assert body['model'] == 'vl-fixture'
        assert parts[0]['type'] == 'text' and parts[0]['text'].endswith('这张图里是什么'), parts[0]
        url = parts[1]['image_url']['url']
        head, payload = url.split(',', 1)
        assert head == 'data:image/png;base64', head
        assert base64.b64decode(payload) == image.read_bytes()
        saved = next((ws / '.会话').glob('*.json'))
        data = json.loads(saved.read_text())
        assert any(isinstance(m.get('content'), list) for m in data['消息'])
        print('vision: real PNG -> image_url data URL, text+image in one message, saved and reloaded, guards passed')


if __name__ == '__main__':
    main()