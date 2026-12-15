#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
python3 - <<'PY'
import os, pathlib, shlex, shutil, subprocess, tempfile
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
with tempfile.TemporaryDirectory(prefix='mxy-persistence-') as directory:
    root = pathlib.Path(directory)
    sources = [p for p in sorted(pathlib.Path('src').glob('*.c')) if p.name != 'main.c']
    wraps = ['mkstemp', 'write', 'rename', 'cJSON_Duplicate', 'llm_chat']
    cmd = [cc, '-std=c11', '-O1', '-g', *shlex.split(os.environ.get('CFLAGS', '')),
           'test/test_persistence.c', *sources, *['-Wl,--wrap='+f for f in wraps], '-lm', '-o', root/'test']
    subprocess.run(cmd, check=True)
    (root/'ws').mkdir()
    subprocess.run([root/'test', root/'ws'], env=dict(os.environ, HOME=str(root), MXY_CONFIG=str(root / "isolated-config")), check=True)
PY
