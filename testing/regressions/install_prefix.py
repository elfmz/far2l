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
        'set(INSTALL_DIR "${CMAKE_BINARY_DIR}/install")\n'
        f'include("{(root / "cmake/RemovePlugin.cmake").as_posix()}")\n' + '\n'.join(rules) + '\n'
        'install(DIRECTORY "${INSTALL_DIR}/" DESTINATION lib/far2l COMPONENT base)\n')
    subprocess.run(['cmake', '-S', tmp, '-B', build, f'-DCMAKE_INSTALL_PREFIX={configured}'], check=True)
    paths = []
    for rule in rules:
        name, abi = rule.split('(')[1][:-1].split()
        paths.append(Path('lib/far2l/Plugins') / name / 'plug' / f'{name}.far-plug-{abi}')
    assert len(set(paths)) == len(paths)
    # Simulate the output left from a previous build with all plugins enabled.
    built = build / 'install'
    for path in paths:
        old = built / path.relative_to('lib/far2l')
        old.parent.mkdir(parents=True, exist_ok=True)
        old.write_bytes(b'old')
        old.with_name('settings.ini').write_bytes(b'local')
    (built / 'keep').write_bytes(b'keep')
    subprocess.run(['cmake', '-S', tmp, '-B', build], check=True)
    assert not any((built / p.relative_to('lib/far2l')).exists() for p in paths)
    assert all((built / p.relative_to('lib/far2l')).with_name('settings.ini').read_bytes() == b'local'
               for p in paths)
    for prefix in (configured, override, Path(str(stage) + str(override))):
        for path in paths:
            (prefix / path).parent.mkdir(parents=True, exist_ok=True)
            (prefix / path).write_bytes(b'old')
            (prefix / path).with_name('local.ini').write_bytes(b'local')
        (prefix / 'keep').write_bytes(b'keep')
    install = ['cmake', '--install', build, '--prefix', override, '--component']
    staged = Path(str(stage) + str(override))
    env = dict(os.environ, DESTDIR=str(stage))
    # A packager may use DESTDIR with the configured prefix and no --prefix.
    packaged = Path(str(stage) + str(configured))
    default_install = ['cmake', '--install', build]
    assert not packaged.exists()
    subprocess.run(default_install, env=env, check=True)
    assert (packaged / 'lib/far2l/keep').read_bytes() == b'keep'
    assert not any((packaged / p).exists() for p in paths)
    for path in paths:
        (packaged / path).parent.mkdir(parents=True, exist_ok=True)
        (packaged / path).write_bytes(b'old')
    subprocess.run(default_install, env=env, check=True)
    assert not any((packaged / p).exists() for p in paths)
    assert all((folder / p).is_file() for folder in (configured, override, staged) for p in paths)
    subprocess.run([*install, 'base'], env=env, check=True)
    assert all((staged / p).is_file() for p in paths)
    for _ in range(2):
        subprocess.run([*install, 'system'], env=env, check=True)
    assert all(not (staged / p).exists() for p in paths)
    assert all((folder / p).read_bytes() == b'old' for folder in (configured, override) for p in paths)
    subprocess.run(install[:-1], env=env, check=True)
    assert not any((staged / p).exists() for p in paths)
    assert (staged / 'lib/far2l/keep').read_bytes() == b'keep'
    assert (staged / 'keep').read_bytes() == b'keep'
    assert all((staged / p).with_name('local.ini').read_bytes() == b'local' for p in paths)
    env.pop('DESTDIR')
    subprocess.run([*install, 'system'], env=env, check=True)
    assert all(not (override / p).exists() and (configured / p).is_file() for p in paths)
    assert all((override / p).with_name('local.ini').read_bytes() == b'local' for p in paths)
    print(f'{len(paths)} plugin cleanup rules confined to the install prefix')
