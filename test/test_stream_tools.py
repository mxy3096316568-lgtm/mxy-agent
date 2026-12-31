#!/usr/bin/env python3
"""Run inside an isolated temporary workspace. All API traffic uses an executable stub."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
KEY = 'FAKE_ONLY'
ENDPOINT = 'https://offline.invalid/v1/chat/completions'


def packet(delta, **fields):
    choice = dict(index=0, delta=delta, **fields)
    return 'data: ' + json.dumps({'choices': [choice]}, ensure_ascii=False) + '\n\n'


def call(name, args, index=0, ident=None):
    return {'index': index, 'id': ident or f'call_{index}', 'type': 'function',
            'function': {'name': name, 'arguments': args if isinstance(args, str) else json.dumps(args)}}


def fake_curl():
    argv = sys.argv[1:]
    if argv == ['--version']:
        return 0
    assert argv[argv.index('--url') + 1] == ENDPOINT and KEY not in repr(argv)
    header = Path(argv[argv.index('--header') + 1][1:])
    assert header.stat().st_mode & 0o077 == 0
    assert header.read_text().splitlines()[0] == 'Authorization: Bearer ' + KEY
    body = json.loads(Path(argv[argv.index('--data-binary') + 1][1:]).read_text())
    mode = os.environ['FIXTURE_MODE']
    if mode == 'cancel':
        sys.stdout.write('data: {')
        sys.stdout.flush()
        time.sleep(8)
        return 0
    if not body['stream']:
        assert body['model'] == 'fixture' and '--fail-with-body' in argv
        print('mock diagnostic response')
        return 22 if mode == 'diag-fail' else 0
    assert body['stream'] is True and body['stream_options'] == {'include_usage': True}
    wire = re.compile(r'[A-Za-z0-9_-]{1,64}')
    names = [t['function']['name'] for t in body.get('tools', [])]
    assert len(set(names)) == len(names) and all(wire.fullmatch(n) for n in names)
    for msg in body['messages']:
        assert '时间戳' not in msg
        for tc in msg.get('tool_calls', []):
            assert wire.fullmatch(tc['function']['name'])
    if mode in ('old-history', 'old-response'):
        assert 'tools' not in body and len(body['messages']) == 2
        tc = body['messages'][0]['tool_calls'][0]
        assert tc['id'] == body['messages'][1]['tool_call_id'] == 'old-call'
        assert tc['function']['arguments'] == '{ "name": "老插件" }'
        assert body['messages'][1]['content'] == '老插件'
        if mode == 'old-response':
            print(packet({'tool_calls': [call(tc['function']['name'], {})]}, finish_reason='tool_calls'))
        else:
            print(packet({'content': 'history accepted'}, finish_reason='stop'))
        print('data: [DONE]\n')
        return 0
    assert body['model'] == 'fixture' and body['reasoning_effort'] == 'medium'
    trace = Path(os.environ['FIXTURE_TRACE'])
    with trace.open('a') as f:
        print(json.dumps(body), file=f)
    if body['messages'][-1]['role'] == 'tool':
        modes = [packet({'content': 'completed'}), 'data: [DONE]\n\n']
        code = 0
    else:
        scenario = json.loads(Path(os.environ['FIXTURE_PAYLOAD']).read_text())
        modes, code = scenario['chunks'], scenario['exit']
    for data in modes:
        sys.stdout.write(data)
        sys.stdout.flush()
    return code


def regress():
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    with tempfile.TemporaryDirectory(prefix='mxy-stream-') as tmp:
        base = Path(tmp)
        ws = base / "work space's"
        conf = ws / '配置'
        conf.mkdir(parents=True)
        plug = ws / 'plugins' / 'fixture'
        plug.mkdir(parents=True)
        (plug / 'plugin.json').write_text(json.dumps({
            'name': 'fixture', 'command': "printf 'FIXTURE_OK:%s' \"$MXY_PLUGIN_ARGS\"",
            'params': {'type': 'object', 'properties': {'name': {'type': 'string'}, 'value': {'type': 'string'}}},
            'confirm': True}))
        def add_plugin(name, marker):
            directory = ws / 'plugins' / name
            directory.mkdir()
            (directory / 'plugin.json').write_text(json.dumps({
                'name': name, 'description': marker, 'command': f'printf {marker}'}))

        add_plugin('示例.工具', 'UNICODE_PLUGIN')
        fake = base / 'curl-fixture'
        # Execute this file with the interpreter, retaining its argument vector verbatim.
        import shlex
        fake.write_text('#!/bin/sh\nexec ' + shlex.quote(sys.executable) + ' ' +
                        shlex.quote(str(Path(__file__).resolve())) + ' --fake-curl "$@"\n')
        fake.chmod(0o700)
        (conf / 'config.txt').write_text(f'WORKSPACE = {ws}\nAPI_KEY = {KEY}\nENDPOINT = {ENDPOINT}\nMODEL = fixture\nCURL = {fake}\nAUTO_TITLE = off\nHANDOFF_EVERY = 0\nMAX_TURNS = 3\nAUTO_ALLOW = on\n')
        (conf / '危险命令.txt').write_text('mxy-approval-fixture\n')
        stub = base / 'mxy-approval-fixture'
        stub.write_text('#!/bin/sh\nprintf APPROVAL_STUB_RAN\n')
        stub.chmod(0o700)
        sources = sorted((ROOT / 'src').glob('*.c'))
        flags = [cc, '-std=c11', '-O1', '-I', str(ROOT / 'src')]
        cli, probe = base / 'mxy', base / 'probe'
        subprocess.run([*flags, *sources, '-lm', '-o', cli], check=True)
        subprocess.run([*flags, ROOT / 'test/test_stream_tools.c', *(s for s in sources if s.name != 'main.c'), '-lm', '-o', probe], check=True)
        payload = base / 'scenario.json'
        trace = base / 'trace'
        env = dict(os.environ, MXY_CONFIG=str(conf / 'config.txt'), HOME=str(base), TMPDIR=str(base),
                   PATH=f'{base}:{os.environ["PATH"]}', FIXTURE_PAYLOAD=str(payload), FIXTURE_TRACE=str(trace))

        def invoke(mode, *args):
            return subprocess.run(args, cwd=ws, env=dict(env, FIXTURE_MODE=mode), stdin=subprocess.DEVNULL,
                                  capture_output=True, text=True, timeout=15)

        def chat(chunks, *, exit=0, ok=True, runs=0, requests=None):
            trace.write_text('')
            payload.write_text(json.dumps({'chunks': chunks, 'exit': exit}))
            p = invoke('chat', cli, '-p', 'fixture prompt')
            assert (p.returncode == 0) == ok, (p.returncode, p.stdout[-800:], p.stderr)
            assert p.stdout.count('[结果]') == runs, p.stdout[-800:]
            if requests is not None:
                assert len(trace.read_text().splitlines()) == requests, (trace.read_text(), p.stdout[-800:])
            return p.stdout

        done = 'data: [DONE]\n\n'
        tail = 'HTTP_CODE:200\n'
        valid = call('fixture', {'value': 'business'})
        def batch(*calls):
            return packet({'tool_calls': calls}, finish_reason='tool_calls')

        # A failed first save must cost zero requests; an invalid config must fail closed.
        session_dir = ws / '.会话'
        session_dir.write_text('storage fixture')
        chat([], ok=False, requests=0)
        assert session_dir.read_text() == 'storage fixture'
        session_dir.unlink()
        config_file = conf / 'config.txt'
        original_config = config_file.read_text()
        config_file.write_text('MAX_TURNS=invalid\n')
        chat([], ok=False, requests=0)
        config_file.write_text(original_config.replace('MAX_TURNS = 3', 'MAX_TURNS = 1'))
        assert '尚未完成' in chat([batch(valid), done], ok=False, runs=1, requests=1)
        config_file.write_text(original_config.replace('AUTO_TITLE = off\n', ''))
        chat([packet({'content':'local title'}), done], requests=1)
        config_file.write_text(original_config)
        chat([], exit=28, ok=False, requests=1)
        chat(['HTTP_CODE:503\n'], ok=False, requests=1)
        chat(['HTTP_CODE:400\n'], ok=False, requests=1)
        assert 'HTML 网页' in chat(['<!doctype html><html></html>\n', tail], ok=False, requests=1)
        invalid = session_dir / 'bad.json'
        invalid.write_text('{"标题":"broken"}')
        assert invoke('chat', cli, '--自检').returncode != 0
        invalid.unlink()
        text = packet({'content': 'partial'})
        chat([text], exit=18, ok=False, requests=1)
        chat([text], ok=False, requests=1)
        chat([text, done], exit=18, ok=False, requests=1)
        chat([text, done, 'HTTP_CODE:503\n'], ok=False, requests=1)
        long_text = 'a' * 90000 + '中文尾'
        assert long_text in chat([packet({'content': long_text}), done, tail])
        assert 'finish-only' in chat([packet({'content': 'finish-only'}, finish_reason='stop'), tail])
        chat([packet({'content': 'partial'}, finish_reason='length'), done], ok=False)
        chat([packet({'tool_calls': [call('fixture', '{')]})], exit=18, ok=False, requests=1)
        # 参数文本解析不了（协议层坏批次）：整批拒绝，绝不拿半截参数执行。
        for broken in [call('fixture', '{', 1), call('fixture', '{} trailing', 1),
                       call('fixture', [], 1), call('fixture', {}, 1, 'call_0')]:
            chat([batch(valid, broken), done, tail], ok=False, requests=1)
        # 9.1.14：工具名不存在不是协议层坏批次 —— 内核跳过这一条、塞一句提示、
        # 好的照常执行，整轮照旧成功（退出码 0）。
        skipped = chat([batch(valid, call('unknown-fixture', {}, 1)), done, tail],
                       runs=1, requests=2)
        assert 'unknown-fixture' in skipped and '不存在' in skipped, skipped[-500:]
        assert 'FIXTURE_OK' in skipped, skipped[-500:]
        # 参数能解析但不符合工具约束：只跳过这一条，好的照常执行。
        for bad in [call('写文件', {'path': 'bad-args-target'}, 1),
                    call('调用工具', {'name': '写文件', 'args': {}}, 1)]:
            output = chat([batch(valid, bad), done, tail], runs=1, requests=2)
            assert '参数无效' in output, output[-500:]
        assert not (ws / 'bad-args-target').exists()
        assert 'FIXTURE_OK' in chat([batch(valid), done, tail], runs=1, requests=2)
        def requests():
            return [json.loads(line) for line in trace.read_text().splitlines()]

        def wire_for(body, description):
            return next(t['function']['name'] for t in body['tools']
                        if t['function']['description'].startswith(description))

        first = requests()[0]
        candidate = wire_for(first, 'UNICODE_PLUGIN')
        add_plugin(candidate, 'ASCII_PLUGIN')
        chat([packet({'content': 'discover'}), done], requests=1)
        advertised = requests()[0]
        unicode_alias = wire_for(advertised, 'UNICODE_PLUGIN')
        assert unicode_alias != candidate and wire_for(advertised, 'ASCII_PLUGIN') == candidate
        # Split an advertised alias across SSE events. A real ASCII name claims its spelling.
        args_text = '{ "name": "示例.工具" }'
        first_part = packet({'tool_calls': [call(unicode_alias[:2], '', ident='unicode')]})
        rest = {'index': 0, 'function': {'name': unicode_alias[2:], 'arguments': args_text}}
        sessions = ws / '.会话'
        before = set(sessions.glob('*.json'))
        output = chat([first_part, batch(rest, call(candidate, {}, 1)), done], runs=2, requests=2)
        assert 'UNICODE_PLUGIN' in output and 'ASCII_PLUGIN' in output
        initial, replay = requests()
        assert initial['tools'] == replay['tools'] == advertised['tools']
        assistant = next(m for m in replay['messages'] if m.get('tool_calls'))
        calls = assistant['tool_calls']
        assert [c['function']['name'] for c in calls] == [unicode_alias, candidate]
        assert calls[0]['function']['arguments'] == args_text
        assert [m['tool_call_id'] for m in replay['messages'] if m['role'] == 'tool'] == ['unicode', 'call_1']
        saved, = set(sessions.glob('*.json')) - before
        saved_assistant = next(m for m in json.loads(saved.read_text())['消息'] if m.get('tool_calls'))
        assert '时间戳' in saved_assistant
        assert [c['function']['name'] for c in saved_assistant['tool_calls']] == ['示例.工具', candidate]
        # Exercise both strict and legacy gateway spellings through the existing approval path.
        forbidden = {'command': 'mxy-approval-fixture'}
        shell_alias = wire_for(advertised, '在手机终端跑 shell 命令，工作目录是工作区根')
        for name, args in [(shell_alias, forbidden), ('执行命令', forbidden),
                           ('调用工具', {'name': '执行命令', 'args': forbidden})]:
            output = chat([batch(call(name, args)), done], runs=1)
            # 9.1.x 之后：危险命令清单里的命令在防注入闸就被硬拒（早于确认闸），
            # 非交互模式连确认都不会弹。拦住的结论不变：stub 一个字都没跑。
            assert 'APPROVAL_STUB_RAN' not in output, output[-400:]
            assert '防注入硬拒' in output or '[跳过]' in output, output[-400:]
        file = ws / 'new/nested/result'
        chat([batch(call('写文件', {'path': 'new/nested/result', 'content': 'fixture'})), done], runs=1)
        assert file.read_text() == 'fixture'
        output = chat([batch(call('写文件', {'path': 'new/nested/result'})), done], runs=0)
        assert '参数无效' in output and file.read_text() == 'fixture'
        chat([batch(call('写文件', {'path': 'new/nested/result', 'content': ''})), done], runs=1)
        assert file.read_bytes() == b''
        outside = base / 'outside'
        outside.mkdir()
        (ws / 'alias').symlink_to(outside)
        (ws / 'dangling').symlink_to(outside / 'missing')
        for target in ['alias/sub/new', 'dangling', 'absent/../../outside/new']:
            chat([batch(call('写文件', {'path': target, 'content': 'fixture'})), done], runs=1)
        assert list(outside.iterdir()) == []
        for mode, success in [('diag-ok', True), ('diag-fail', False)]:
            p = invoke(mode, cli, '--测试')
            assert (p.returncode == 0) == success and 'mock diagnostic response' in p.stdout, (p.stdout, p.stderr)
        p = invoke('cancel', probe, ws, fake)
        assert p.returncode == 0, (p.returncode, p.stdout, p.stderr)
        assert not list(base.glob('.mxy-request-*')) and not list(base.glob('.mxy-error-*'))
        # 9.1.31（F3/F5）：三种参数顺序都要能拿到 prompt。
        # 以前 `-p --json "问题"` 里那个 "问题" 谁都不收 —— 静默进交互界面。
        ready = [packet({'content': 'ok'}), done, tail]
        for args in (['-p', '--json', 'fixture prompt'], ['--json', '-p', 'fixture prompt']):
            trace.write_text('')
            payload.write_text(json.dumps({'chunks': ready, 'exit': 0}))
            p = invoke('chat', cli, *args)
            assert p.returncode == 0, (args, p.stdout[-400:], p.stderr)
            assert json.loads(p.stdout.strip().splitlines()[-1]).get('reply') == 'ok', (args, p.stdout[-400:])
            assert len(trace.read_text().splitlines()) == 1, args
        newest = max(sessions.glob('*.json'), key=lambda f: f.stat().st_mtime)
        trace.write_text('')
        payload.write_text(json.dumps({'chunks': ready, 'exit': 0}))
        p = invoke('chat', cli, '-p', '--resume', newest.stem, '--json', 'fixture prompt')
        assert p.returncode == 0, (p.stdout[-400:], p.stderr)
        assert json.loads(p.stdout.strip().splitlines()[-1]).get('reply') == 'ok', p.stdout[-400:]
        assert len(trace.read_text().splitlines()) == 1
        print(p.stdout.strip()[:200])
        print('OK stream terminal states, 90 KB event, batch rejection, unattended policy, files, diagnostic CLI, arg order')


if __name__ == '__main__':
    if sys.argv[1:2] == ['--fake-curl']:
        del sys.argv[1]
        sys.exit(fake_curl())
    regress()
