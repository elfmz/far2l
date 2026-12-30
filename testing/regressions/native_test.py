"""Build a standalone C++17 regression with local test doubles."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def section(path, start, end):
    text = (ROOT / path).read_text()
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


def check(name, source):
    with tempfile.TemporaryDirectory(prefix='far2l-test-') as tmp:
        cpp = Path(tmp) / 'test.cpp'
        exe = Path(tmp) / 'test'
        cpp.write_text(source)
        flags = shlex.split(os.environ.get('CXXFLAGS', ''))
        includes = ['-I' + str(ROOT / path) for path in ('.', 'WinPort', 'utils/include')]
        subprocess.run([*shlex.split(os.environ.get('CXX', 'c++')), '-std=c++17',
                        *flags, '-UNDEBUG', *includes, cpp, '-o', exe], check=True)
        subprocess.run([exe, tmp], cwd=tmp, check=True, timeout=30)
        print(name + ' passed')
