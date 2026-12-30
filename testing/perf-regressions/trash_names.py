"""Exercise the Finder branch with an osascript stub and no filesystem deletion."""
from common import ROOT
import os
from pathlib import Path
import subprocess
import tempfile

script = ROOT / 'far2l/bootstrap/trash.sh'
with tempfile.TemporaryDirectory(prefix='far2l-trash-') as directory:
    path = Path(directory)
    stub = path / 'osascript'
    stub.write_text(
        '#!/bin/sh\n'
        '[ "$#" -eq 2 ] && [ "$1" = - ] || exit 3\n'
        'printf "%s" "$2"\n'
        '/bin/cat > "$FAR2L_TEST_TRASH_SCRIPT"\n'
    )
    stub.chmod(0o700)
    script_log = path / 'script'
    env = dict(os.environ, HOME=directory, PATH=directory, FAR2L_TEST_TRASH_SCRIPT=str(script_log))
    scripts = []
    for name in ["O'Brien.txt", 'a "quoted" name.txt', 'a\\b.txt', 'a\nb.txt']:
        original = str(path / name)
        result = subprocess.run(
            ['/bin/sh', str(script), original, str(path / 'error')],
            check=True, capture_output=True, env=env,
        )
        assert result.stdout == os.fsencode(original)
        scripts.append(script_log.read_text())
    assert len(set(scripts)) == 1
    assert 'item 1 of argv' in scripts[0]
print('Finder trash preserves quoted and literal path characters: PASS')
