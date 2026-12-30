#!/usr/bin/env python3
"""Run with python3 test/test_ui.py. Set MXY_UI_SANITIZE=0 for PTY-only builds."""
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time

ROOT = Path(__file__).resolve().parents[1]


def compile_tests(build):
    cc = [os.environ.get('CC', 'clang'), '-std=c11', '-D_GNU_SOURCE', '-O1', '-g',
          '-I', str(ROOT / 'src')]
    if os.environ.get('MXY_UI_SANITIZE', '1') != '0':
        cc += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    objects = []
    for source in sorted((ROOT / 'src').glob('*.c')):
        if source.name in ('main.c', 'ui.c'):
            continue
        obj = build / (source.stem + '.o')
        subprocess.run([*cc, '-c', source, '-o', obj], check=True)
        objects.append(obj)
    fixture, app = build / 'fixture', build / 'mxy'
    subprocess.run([*cc, ROOT / 'test/test_ui_state.c', *objects, '-lm', '-o', fixture], check=True)
    # Count saves through the real interactive entry point, including rapid repeated signals.
    wrapper = build / 'save-count.c'
    wrapper.write_text('#include "core.h"\n#include <unistd.h>\n'
                       'int __real_session_save(Session *);\n'
                       'int __wrap_session_save(Session *s) {\n'
                       '    write(2, "<test-save>", 11); return __real_session_save(s);\n}\n')
    subprocess.run([*cc, ROOT / 'src/main.c', ROOT / 'src/ui.c', *objects, wrapper,
                    '-Wl,--wrap=session_save', '-lm', '-o', app], check=True)
    return fixture, app


class Terminal:
    def __init__(self, command, env, rows, cols):
        self.master, self.slave = pty.openpty()
        self.resize(rows, cols)
        self.original = termios.tcgetattr(self.slave)
        self.process = subprocess.Popen(command, stdin=self.slave, stdout=self.slave,
                                        stderr=self.slave, env=env)
        self.output = bytearray()
        self.offset = 0

    def resize(self, rows, cols):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        os.close(self.slave)
        os.close(self.master)

    def expect(self, text):
        needle = text.encode()
        deadline = time.monotonic() + 10
        while self.output.find(needle, self.offset) < 0:
            wait = deadline - time.monotonic()
            if wait <= 0 or not select.select([self.master], [], [], wait)[0]:
                raise AssertionError(f'missing {text!r}: {self.output[-1800:]!r}')
            self.output.extend(os.read(self.master, 65536))
        self.offset = self.output.index(needle, self.offset) + len(needle)

    def finish(self, code):
        assert self.process.wait(10) == code, self.output[-1800:]
        while select.select([self.master], [], [], 0)[0]:
            self.output.extend(os.read(self.master, 65536))
        assert termios.tcgetattr(self.slave) == self.original
        assert b'AddressSanitizer' not in self.output and b'runtime error:' not in self.output


def run_tests(build):
    fixture, app = compile_tests(build)
    workspace = build / 'work'
    (workspace / '配置').mkdir(parents=True)
    (workspace / '.会话').mkdir()
    config = workspace / '配置/config.txt'
    config.write_text(f'WORKSPACE={workspace}\nAPI_KEY=offline-fixture\nENDPOINT=http://127.0.0.1:1\n')
    env = {**os.environ, 'HOME': str(build), 'MXY_CONFIG': str(config),
           'UBSAN_OPTIONS': 'halt_on_error=1'}
    subprocess.run([fixture, workspace], env=env, stdout=subprocess.DEVNULL, check=True, timeout=20)

    for action, expected in [('approve', 1), ('early', 0), ('signal', 0), ('resize', 1)]:
        with Terminal([fixture, workspace, str(expected)], env, 4, 20) as tty:
            tty.expect('fixture-tool')
            tty.expect('first-target')
            tty.expect('空格翻页')
            if action == 'early':
                os.write(tty.master, b'y')
            elif action == 'signal':
                tty.process.send_signal(signal.SIGTERM)
            else:
                if action == 'resize':
                    tty.resize(10, 40)
                    tty.process.send_signal(signal.SIGWINCH)
                else:
                    os.write(tty.master, b' ')
                    tty.expect('空格翻页')
                    os.write(tty.master, b' ')
                tty.expect('last-target')
                tty.expect('y 允许')
                os.write(tty.master, b'y')
            tty.expect(f'confirmation={expected}')
            tty.finish(0)

    for sig in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
        with Terminal([app, '-w', workspace], env, 24, 78) as tty:
            tty.expect('输入 /help')
            os.write(tty.master, b'\t')
            tty.expect('数据视图')
            tty.process.send_signal(sig)
            tty.expect('\x1b[?1049l')
            tty.finish(128 + sig)
            assert tty.output.count(b'<test-save>') == 1
            assert b'\x1b[?25h' in tty.output
    fake = build / 'curl-fixture'
    fake.write_text('#!/bin/sh\nprintf \'%s\\n\\n\' \'data: {"choices":[{"index":0,"delta":{"content":"busy-token"}}]}\'\nexec sleep 20\n')
    fake.chmod(0o700)
    with config.open('a') as stream:
        stream.write(f'CURL={fake}\nAUTO_TITLE=off\n')
    with Terminal([app, '-w', workspace], env, 24, 78) as tty:
        tty.expect('输入 /help')
        os.write(tty.master, b'busy-utterance\r')
        tty.expect('busy-token')
        tty.process.send_signal(signal.SIGTERM)
        tty.expect('\x1b[?1049l')
        tty.finish(128 + signal.SIGTERM)
    saved = [json.loads(p.read_text())['消息'] for p in (workspace / '.会话').glob('*.json')]
    assert saved and all(isinstance(history, list) for history in saved)
    assert any(any((m.get('content') or '').endswith('busy-utterance') for m in history) for history in saved)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='mxy-ui-') as directory:
        run_tests(Path(directory))
    print('TUI cache, reset, queues, confirmation, signal exit and terminal restoration passed')
