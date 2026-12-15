#!/usr/bin/env python3
"""Offline: conflict backups are moved to an archive, never deleted; status shows reasoning."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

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
    int 总数 = 0;
    int 移 = memory_archive_conflict_backups(&cfg, 20, &总数);
    printf("total=%d moved=%d other=%ld\n", 总数, 移, memory_other_instance(&cfg));
    return 0;
}
'''


def main():
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    src = ROOT / 'src'
    with tempfile.TemporaryDirectory(prefix='mxy-backup-') as folder:
        t = Path(folder); ws = t / 'ws'
        (ws / '配置').mkdir(parents=True); (ws / '.会话').mkdir(); (ws / '05-交接').mkdir()
        for i in range(25):
            f = ws / '.会话' / f's.json.external-{i:06d}'
            f.write_text(f'fixture-{i}')
            os.utime(f, (1700000000 + i * 60, 1700000000 + i * 60))
        (ws / '配置/config.txt').write_text(
            f'WORKSPACE={ws}\nAPI_KEY=offline\nENDPOINT=https://offline.invalid/v1/chat/completions\nMODEL=m\nREASONING=high\n')
        probe = t / 'probe'
        sources = [p for p in sorted(src.glob('*.c')) if p.name != 'main.c']
        subprocess.run([cc, '-std=c11', '-O1', '-I', str(src), '-o', probe,
                        '-x', 'c', '-', *sources, '-lm'], input=PROBE.encode(), check=True)
        out = subprocess.run([probe, str(ws / '配置/config.txt')], capture_output=True, text=True, check=True).stdout
        assert 'total=25 moved=5 other=0' in out, out
        left = sorted((ws / '.会话').glob('*.external-*'))
        moved = sorted((ws / '05-交接/会话备份').glob('*.external-*'))
        assert len(left) == 20 and len(moved) == 5, (len(left), len(moved))
        # 保留的是最新的 20 个，移走的是最旧的 5 个，且内容原样
        assert moved[0].name.endswith('000000') and moved[-1].name.endswith('000004')
        assert (moved[0]).read_text() == 'fixture-0'
        # 再跑一次：不重复搬、不覆盖
        again = subprocess.run([probe, str(ws / '配置/config.txt')], capture_output=True, text=True, check=True).stdout
        assert 'total=20 moved=0 other=0' in again, again
        # 并发实例检测：锁文件里活的进程号应被识别；死进程号不算
        sleeper = subprocess.Popen(['sleep', '30'])
        lock = ws / '.会话' / 'live.json.lock'
        lock.write_text(f'{sleeper.pid}\n')
        live = subprocess.run([probe, str(ws / '配置/config.txt')], capture_output=True, text=True, check=True).stdout
        assert f'other={sleeper.pid}' in live, live
        sleeper.terminate(); sleeper.wait()
        lock.write_text('999999\n')
        dead = subprocess.run([probe, str(ws / '配置/config.txt')], capture_output=True, text=True, check=True).stdout
        assert 'other=0' in dead, dead
        print('backups: 25 -> keep 20, move 5 into 05-交接/会话备份 (nothing deleted, no overwrite)')
        print('other-instance: live pid detected, stale pid ignored')


if __name__ == '__main__':
    main()