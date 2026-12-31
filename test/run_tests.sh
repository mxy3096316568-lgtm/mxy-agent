#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."

cc=${CC:-cc}
if ! command -v "$cc" >/dev/null; then cc=clang; fi

python3 - "$cc" <<'PY'
import os
import subprocess
import sys
import tempfile
from pathlib import Path

cc = sys.argv[1]
flags = ['-std=c11', '-O2', '-Wall', '-Wextra']
sources = [str(path) for path in sorted(Path('src').glob('*.c')) if path.name != 'main.c']
with tempfile.TemporaryDirectory(prefix='mxy-review-') as directory:
    root = Path(directory)
    gates = root / 'tool_gates'
    gate_sources = [path for path in sources if not path.endswith('core.c')]
    subprocess.run([cc, *flags, '-o', str(gates), 'test/test_tool_gates.c',
                    *gate_sources, '-lm'], check=True)
    got = subprocess.run([str(gates)], check=True, capture_output=True, text=True)
    want = Path('test/test_tool_gates.golden').read_text()
    assert got.stdout == want, '工具闸门行为变了（与 golden 不符）'
    print('tool gates match golden: passed', flush=True)

    breaker = root / 'breaker'
    subprocess.run([cc, *flags, '-o', str(breaker), 'test/test_tool_breaker.c',
                    *gate_sources, '-lm'], check=True)
    subprocess.run([str(breaker)], check=True)

    keys = root / 'keys'
    key_sources = [path for path in sources if path.split('/')[-1] != 'ui.c']
    subprocess.run([cc, *flags, '-o', str(keys), 'test/test_keys.c',
                    *key_sources, '-lm'], check=True)
    got = subprocess.run([str(keys), str(root / 'keys-work')], check=True,
                         capture_output=True, text=True)
    want = Path('test/test_keys.golden').read_text()
    assert got.stdout == want, '按键分派行为变了（与 golden 不符）'
    print('key dispatch match golden: passed', flush=True)

    reader = root / 'reader'
    subprocess.run([cc, *flags, '-o', reader, 'test/test_read_file_limited.c', 'src/util.c'], check=True)
    subprocess.run([reader], check=True)

    tools = root / 'tools'
    subprocess.run([cc, *flags, '-o', tools, 'test/test_review_tools.c', *sources, '-lm'], check=True)
    workspace = root / "自定义 工作区's"
    config = root / "模型 配置's.txt"
    fake_home = root / "模拟 家目录's"
    stub_bin = root / 'bin'
    log_dir = workspace / '03-临时'
    log_dir.mkdir(parents=True)
    stub_bin.mkdir()
    config.touch()
    (workspace / '测试.txt').write_text('A中文🙂\n', encoding='utf-8')
    # 验证提示词作为单个参数原样传递，替身只记录参数和配置路径。
    prompt = "整理 \"日志\"、'记录' 和 $USER\n第二行\\"
    received = root / 'received'
    stub = stub_bin / 'mxy'
    stub.write_text('#!/bin/sh\n[ "$#" -eq 2 ] && [ "$1" = -p ] || exit 3\nprintf \'%s\\0%s\' "$MXY_CONFIG" "$2" > "$RECEIVED"\n', encoding='utf-8')
    stub.chmod(0o700)
    # 生成的脚本会优先找 Termux 的 bin。用 Bash 函数拦截，确保只运行替身。
    hook_env = root / 'hook-test-env'
    hook_env.write_text('mxy() { "$MXY_TEST_STUB" "$@"; }\n', encoding='utf-8')
    env = dict(os.environ, HOME=str(fake_home), PATH=f'{stub_bin}:{os.environ["PATH"]}', RECEIVED=str(received))
    subprocess.run([tools, workspace, config, prompt], env=env, check=True)
    hook = fake_home / '.termux/tasker/回归.sh'
    subprocess.run(['bash', '-n', hook], check=True)
    subprocess.run(['bash', hook], cwd=root, env=dict(env, BASH_ENV=str(hook_env), MXY_TEST_STUB=str(stub)), check=True)
    assert received.read_bytes().split(b'\0') == [str(config.resolve()).encode(), prompt.encode()]
    assert (log_dir / 'mxy-自动.log').is_file()
    assert (hook.stat().st_mode & 0o777) == 0o700
    print('tool read UTF-8 boundary and Tasker wrapper: passed', flush=True)

    build_root = root / 'build'
    build_root.mkdir()
    (build_root / 'build.sh').write_bytes(Path('build.sh').read_bytes())
    (build_root / 'src').mkdir()
    (build_root / 'src/probe.c').write_text('int main(void) { return 0; }\n')
    prefix = root / 'prefix'
    (prefix / 'bin').mkdir(parents=True)
    old_local = build_root / 'mxy'
    old_installed = prefix / 'bin/mxy'
    old_local.write_bytes(b'local old binary')
    old_installed.write_bytes(b'installed old binary')
    # 9.1.31（F9）：build.sh 改成 clang 优先（tcc 加固不全只作兜底），
    # 所以替身要把 clang 和 tcc 两个名字都占住，否则会真去调本机 clang。
    for cc_name in ('clang', 'tcc'):
        fake_cc = stub_bin / cc_name
        fake_cc.write_text('#!/bin/sh\nwhile [ "$1" != -o ]; do shift; done\nprintf partial > "$2"\nprintf "mock compile failure\\n" >&2\nexit 7\n')
        fake_cc.chmod(0o700)
    proc = subprocess.run(['bash', 'build.sh'], cwd=build_root, env=dict(env, PREFIX=str(prefix)), capture_output=True)
    assert proc.returncode != 0
    assert b'mock compile failure' in proc.stdout
    assert old_local.read_bytes() == b'local old binary'
    assert old_installed.read_bytes() == b'installed old binary'
    assert list(build_root.glob('.mxy-build.*')) == []
    print('failed compiler preserves existing executables: passed', flush=True)
PY
