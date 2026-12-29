#!/usr/bin/env python3
"""Offline curl transport fixture, plugin fixtures and public API regression tests."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def fixture():
    args = sys.argv[1:]
    if args == ['--version']:
        return 0
    assert '--include' in args
    root = Path(os.environ['TEST_ROOT'])
    mode = os.environ['TEST_CASE']
    url = args[args.index('--url') + 1]
    assert url in ('http://fixture.invalid/mcp', 'http://second.invalid/mcp')
    sid = "test'" + url.split('/')[2]
    headers = [args[i + 1] for i, arg in enumerate(args) if arg == '--header']
    req = json.loads(Path(args[args.index('--data-binary') + 1][1:]).read_text())
    method = req['method']
    history = root / f'{mode}.jsonl'
    with history.open('a') as stream:
        stream.write(json.dumps([url, method, req.get('id')]) + '\n')
    status, mime = 200, 'application/json'
    extra = ''
    reply = {'jsonrpc': '2.0', 'id': req.get('id')}
    if method == 'initialize':
        assert not any(h.lower().startswith('mcp-session-id:') for h in headers)
        reply['result'] = {'protocolVersion': '2025-03-26'}
        extra = f'mCp-SeSsIoN-Id: {sid}\r\n'
        if mode == 'kits' and len(history.read_text().splitlines()) == 1:
            status = 503
    else:
        assert f'Mcp-Session-Id: {sid}' in headers
        assert 'MCP-Protocol-Version: 2025-03-26' in headers
    if method == 'notifications/initialized':
        assert 'id' not in req
        status = 503 if mode == 'bad_notification' else 202
        body = ''
    elif method == 'tools/list':
        params = req['params']
        if 'cursor' not in params:
            reply['result'] = {'tools': [{'name': 'echo', 'description': 'data: value'}], 'nextCursor': "n ' /"}
        else:
            assert params['cursor'] == "n ' /"
            reply['result'] = {'tools': [{'name': 'time'}]}
            if mode == 'cycle':
                reply['result']['nextCursor'] = params['cursor']
        if mode == 'wrong_id':
            reply['id'] += 1
        if mode == 'late_exit':
            # The full expected envelope is present despite the failed transport.
            reply['result'].pop('nextCursor', None)
        body = json.dumps(reply)
        if mode == 'wrong_type':
            mime = 'text/plain'
        if mode == 'extra_json':
            body += ' trailing junk'
        if 'cursor' in params or mode == 'partial_sse':
            mime = 'Text/Event-Stream; charset=UTF-8'
            note = {'jsonrpc': '2.0', 'method': 'notifications/progress', 'params': {}}
            wrong = dict(reply, id=-2)
            payload = json.dumps(reply, indent=2).splitlines()
            body = (': heartbeat\r\n\r\ndata: ' + json.dumps(note) + '\r\n\r\n'
                    + 'data: ' + json.dumps(wrong) + '\r\n\r\nevent: message\r\n'
                    + ''.join('data: ' + line + '\r\n' for line in payload))
            if mode != 'partial_sse':
                body += '\r\n'
    elif method == 'tools/call':
        status = 404 if mode == 'expired' else 200
        reply['result'] = {'content': [{'type': 'text', 'text': '调用失败：a data: literal'}]}
        body = json.dumps(reply)
    elif method == 'initialize':
        body = json.dumps(reply)
    elif method != 'notifications/initialized':
        raise AssertionError(method)
    sys.stdout.buffer.write(('HTTP/1.1 100 Continue\r\n\r\n' + f'HTTP/1.1 {status} Fixture\r\n'
                             + f'Content-Type: {mime}\r\n' + extra + '\r\n' + body).encode())
    return 18 if mode == 'late_exit' and method == 'tools/list' else 0


def run():
    repo = Path(__file__).resolve().parents[1]
    cc = os.environ.get('CC') or shutil.which('cc') or 'clang'
    with tempfile.TemporaryDirectory(prefix="mxy-kits-'") as tmp:
        root = Path(tmp)
        binary = root / 'probe'
        subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-o', binary,
                        'test/test_mcp_kits.c', 'src/mcp.c', 'src/kits.c', 'src/cJSON.c',
                        'src/config.c', 'src/util.c', '-lm'], cwd=repo, check=True)
        bindir = root / 'bin'
        bindir.mkdir()
        stub = bindir / 'curl'
        shutil.copy(__file__, stub)
        stub.chmod(0o700)
        workspace = root / 'workspace'
        (workspace / '配置').mkdir(parents=True)
        (workspace / '配置/工具包启用.txt').write_text('legacy\n')
        for name, settings in {
            'output': {'类型': '插件', '默认启用': True, '命令': 'python3 emit.py'},
            'legacy': {'命令': 'true'},
            'bad': {'类型': 'mcp', '默认启用': True},
            'remote': {'类型': 'mcp', '地址': 'http://fixture.invalid/mcp'},
        }.items():
            kit = workspace / '工具包' / name
            kit.mkdir(parents=True)
            (kit / '配置.json').write_text(json.dumps(settings, ensure_ascii=False))
        (workspace / '工具包/output/emit.py').write_text(
            "import sys\nfrom pathlib import Path\nsys.stdout.buffer.write(b'x'*29999 + '中'.encode() + b'x'*4000000)\n"
            "sys.stdout.flush()\nPath('finished').touch()\n")
        env = dict(os.environ, PREFIX=str(root), TMPDIR=str(root), HOME=str(root), TEST_ROOT=str(root), TEST_CURL=str(stub),
                   PATH=str(bindir) + os.pathsep + os.environ['PATH'])
        for mode in ('success', 'expired', 'wrong_id', 'wrong_type', 'extra_json', 'bad_notification',
                     'cycle', 'late_exit', 'partial_sse', 'kits'):
            subprocess.run([binary, mode, workspace], env=dict(env, TEST_CASE=mode), check=True, timeout=30)
            rows = [json.loads(line) for line in (root / f'{mode}.jsonl').read_text().splitlines()]
            methods = [r[1] for r in rows]
            if mode == 'success':
                assert methods.count('initialize') == 2 and methods.count('tools/list') == 4
                for endpoint in {r[0] for r in rows}:
                    ids = [r[2] for r in rows if r[0] == endpoint and r[2] is not None]
                    assert len(ids) == len(set(ids))
            if mode == 'expired':
                assert methods.count('initialize') == 2 and methods.count('tools/call') == 1
            if mode == 'kits':
                assert methods == ['initialize', 'initialize', 'notifications/initialized',
                                   'tools/list', 'tools/list', 'tools/call']
                assert (workspace / '工具包/output/finished').is_file()
            assert not list(root.glob('.mxy_mcp_*'))
            print(mode, 'passed', flush=True)


if __name__ == '__main__':
    if Path(sys.argv[0]).name == 'curl':
        sys.exit(fixture())
    run()
