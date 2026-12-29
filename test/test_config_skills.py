"""Run in a private temporary workspace, with linker stubs for offline failure tests."""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--session', action='store_true', help='also test session_send and its visible warning')
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=c11', '-Wall', '-Wextra', '-g', *shlex.split(os.environ.get('CFLAGS', ''))]
wrap = ['open', 'realloc', 'str_dup', 'read_file', 'read_file_limited']
sources = ['src/config.c', 'src/skills.c', 'src/commands.c', 'src/util.c']
if args.session:
    sources = sorted(p for p in (root / 'src').glob('*.c') if p.name != 'main.c')
    flags.append('-DTEST_SESSION')
    wrap.append('llm_chat')
with tempfile.TemporaryDirectory(prefix='mxy-config-test-') as tmp:
    exe = Path(tmp) / 'test-config'
    subprocess.run([cc, *flags, '-Isrc', 'test/test_config_skills.c', *sources,
                    *['-Wl,--wrap=' + symbol for symbol in wrap], '-lm', '-o', exe],
                   cwd=root, check=True)
    subprocess.run([exe], cwd=tmp, check=True, env=dict(os.environ, HOME=tmp), timeout=30)
