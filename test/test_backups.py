#!/usr/bin/env python3
"""Offline: detect another running MXY instance through session lock files."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

PROBE = r'''
#include "core.h"
#include "memory.h"
#include "config.h"
#include <assert.h>
#include <stdio.h>
int main(int argc, char **argv) {
    assert(argc == 2);
    Config cfg; config_init(&cfg);
    assert(config_load(&cfg, argv[1]) == 0);
    printf("other=%ld\n", memory_other_instance(&cfg));
    return 0;
}
'''


def main():
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    src = ROOT / 'src'
    with tempfile.TemporaryDirectory(prefix='mxy-lock-') as folder:
        t = Path(folder); ws = t / 'ws'
        (ws / '配置').mkdir(parents=True); (ws / '.会话').mkdir()
        (ws / '配置/config.txt').write_text(
            f'WORKSPACE={ws}\nAPI_KEY=offline\n'
            'ENDPOINT=https://offline.invalid/v1/chat/completions\nMODEL=m\nREASONING=high\n')
        probe = t / 'probe'
        sources = [p for p in sorted(src.glob('*.c')) if p.name != 'main.c']
        subprocess.run([cc, '-std=c11', '-O1', '-I', str(src), '-o', probe,
                        '-x', 'c', '-', *sources, '-lm'], input=PROBE.encode(), check=True)
        run = lambda: subprocess.run([probe, str(ws / '配置/config.txt')],
                                     capture_output=True, text=True, check=True).stdout
        assert 'other=0' in run()
        # 活的进程号应被识别；死进程号不算
        sleeper = subprocess.Popen(['sleep', '30'])
        lock = ws / '.会话' / 'live.json.lock'
        lock.write_text(f'{sleeper.pid}\n')
        live = run()
        assert f'other={sleeper.pid}' in live, live
        sleeper.terminate(); sleeper.wait()
        lock.write_text('999999\n')
        dead = run()
        assert 'other=0' in dead, dead
        print('other-instance: live pid detected, stale pid ignored')


if __name__ == '__main__':
    main()
