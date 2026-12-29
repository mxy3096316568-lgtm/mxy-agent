#!/usr/bin/env python3
"""Offline: a cancelled stream must leave a visible, valid history entry."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

PROBE = r'''
#include "core.h"
#include "util.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void stop(void) { g_llm_abort = 1; }
int main(int argc, char **argv) {
    assert(argc == 2);
    Config cfg; config_init(&cfg);
    assert(config_load(&cfg, argv[1]) == 0);
    Session *s = session_new(&cfg, (SessionCallbacks){0});
    assert(s);
    g_llm_tick = stop;               /* 模拟用户按 ESC */
    int rc = session_send(s, "请慢慢想一个很长的问题");
    assert(rc != 0);                 /* 取消必须算失败，不能假成功 */
    int n = cJSON_GetArraySize(s->messages);
    assert(n >= 2);                  /* 交接注入 + user + 中断说明 */
    cJSON *last = cJSON_GetArrayItem(s->messages, n - 1);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(last, "role")), "assistant"));
    char *text = message_text(last);
    assert(strstr(text, "被用户中断"));
    free(text);
    /* 悬空调用必须已经补齐：每个 tool_call 都有对应 tool 消息。 */
    int calls = 0, results = 0;
    cJSON *m;
    cJSON_ArrayForEach(m, s->messages) {
        cJSON *tcs = cJSON_GetObjectItem(m, "tool_calls");
        if (cJSON_IsArray(tcs)) calls += cJSON_GetArraySize(tcs);
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(m, "role")), "tool")) results++;
    }
    assert(calls == results);
    /* 落盘并可重开 */
    char sid[sizeof(s->sid)];
    snprintf(sid, sizeof sid, "%s", s->sid);
    assert(session_load(s, sid) == 0);
    assert(cJSON_GetArraySize(s->messages) == n);
    session_free(s); config_free(&cfg);
    puts("interrupt probe ok");
    return 0;
}
'''


def main():
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    src = ROOT / 'src'
    with tempfile.TemporaryDirectory(prefix='mxy-interrupt-') as folder:
        t = Path(folder)
        ws = t / 'ws'
        (ws / '配置').mkdir(parents=True)
        (ws / '.会话').mkdir()
        fake = t / 'curl'
        # 一直不吐数据：让 tick 有机会触发中断。
        fake.write_text('#!/bin/sh\nsleep 5\n')
        fake.chmod(0o700)
        (ws / '配置/config.txt').write_text(
            f'WORKSPACE={ws}\nAPI_KEY=offline\nENDPOINT=https://offline.invalid/v1/chat/completions\n'
            f'MODEL=fixture\nCURL={fake}\nAUTO_TITLE=off\nMAX_TURNS=1\n')
        probe = t / 'probe'
        sources = [p for p in sorted(src.glob('*.c')) if p.name != 'main.c']
        subprocess.run([cc, '-std=c11', '-O1', '-I', str(src), '-o', probe,
                        '-x', 'c', '-', *sources, '-lm'], input=PROBE.encode(), check=True)
        env = dict(os.environ, MXY_CONFIG=str(ws / '配置/config.txt'), HOME=str(t), TMPDIR=str(t))
        subprocess.run([probe, str(ws / '配置/config.txt')], env=env, check=True, timeout=60)
        saved = next((ws / '.会话').glob('*.json'))
        data = json.loads(saved.read_text())
        assert any('[本轮被用户中断' in (m.get('content') or '') for m in data['消息']
                   if isinstance(m.get('content'), str))
        print('interrupt: cancelled turn kept in history, tool calls balanced, reload ok')


if __name__ == '__main__':
    main()