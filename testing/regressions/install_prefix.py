"""Exercise the actual removal rules without installing the application."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'CMakeLists.txt').read_text()
rules = re.findall(r'^\s*(remove_disabled_plugin\([^)]+\))', source, re.M)
# Every module cleanup, including legacy objinfo, uses the same component.
assert not re.search(r'execute_process\(COMMAND [^\n]*Plugins/.*far-plug-', source)
assert {'remove_disabled_plugin(align wide)', 'remove_disabled_plugin(farftp mb)',
        'remove_disabled_plugin(ImageViewer wide)', 'remove_disabled_plugin(objinfo mb)'} <= set(rules)
with tempfile.TemporaryDirectory() as temp:
    tmp = Path(temp)
    build, configured, override, stage = (tmp / name for name in ('b', 'old prefix', 'new prefix', 'stage'))
    (tmp / 'CMakeLists.txt').write_text(
        'cmake_minimum_required(VERSION 3.13)\nproject(cleanup NONE)\n'
        f'include("{(root / "cmake/RemovePlugin.cmake").as_posix()}")\n' + '\n'.join(rules) + '\n')
    subprocess.run(['cmake', '-S', tmp, '-B', build, f'-DCMAKE_INSTALL_PREFIX={configured}'], check=True)
    paths = []
    for rule in rules:
        name, abi = rule.split('(')[1][:-1].split()
        paths.append(Path('lib/far2l/Plugins') / name / 'plug' / f'{name}.far-plug-{abi}')
    assert len(set(paths)) == len(paths)
    for prefix in (configured, override, Path(str(stage) + str(override))):
        for path in paths:
            (prefix / path).parent.mkdir(parents=True, exist_ok=True)
            (prefix / path).write_bytes(b'old')
        (prefix / 'keep').write_bytes(b'keep')
    install = ['cmake', '--install', build, '--prefix', override, '--component']
    staged = Path(str(stage) + str(override))
    env = dict(os.environ, DESTDIR=str(stage))
    subprocess.run([*install, 'base'], env=env, check=True)
    assert all((staged / p).is_file() for p in paths)
    for _ in range(2):
        subprocess.run([*install, 'system'], env=env, check=True)
    assert all(not (staged / p).exists() for p in paths)
    assert all((folder / p).read_bytes() == b'old' for folder in (configured, override) for p in paths)
    assert (staged / 'keep').read_bytes() == b'keep'
    env.pop('DESTDIR')
    subprocess.run([*install, 'system'], env=env, check=True)
    assert all(not (override / p).exists() and (configured / p).is_file() for p in paths)
    print(f'{len(paths)} plugin cleanup rules confined to the install prefix')
