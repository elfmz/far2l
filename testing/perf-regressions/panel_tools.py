"""Check benchmark diagnostics and the permission-sensitive resume fixture."""
import errno
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch, mock_open

from common import ROOT

sys.path.insert(0, str(ROOT / 'WinPort/tests'))
import BenchmarkDirectoryOpen as benchmark
import DirectoryPanelSmoke as panel


class PanelTools(unittest.TestCase):
    def test_phase_report(self):
        with patch.object(benchmark, 'Terminal') as terminal:
            log = terminal.return_value.log
            log.exists.return_value = False

            def measure(rows, baseline=False):
                log.read_text.return_value = rows
                return benchmark.measure('far2l', Path('fixture'), 1, None, phase_report=True,
                                         allow_missing_profiler=baseline)[2]

            row = 'PanelRead error=0 path=fixture/left/sample\n'
            self.assertEqual(measure('', baseline=True), [])
            self.assertEqual(len(measure(row * 2)), 2)
            with self.assertRaises(RuntimeError):
                measure('')
            for bad in (row, row.replace('sample', 'other'), row + row.replace('=0', f'={errno.EIO}')):
                with self.assertRaises(RuntimeError):
                    measure(bad, baseline=True)

    def test_write_only_requires_read_denial(self):
        original = Path.open
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for denied in (False, True):
                case = root / str(denied)
                target = case / 'target'
                target.mkdir(parents=True)

                def probe(path, mode='r', *args, **kwargs):
                    if path == target / 'file.dat' and mode == 'rb':
                        if denied:
                            raise PermissionError
                        return mock_open()()
                    return original(path, mode, *args, **kwargs)

                with patch.object(Path, 'open', probe), patch.object(panel, 'Terminal', side_effect=StopIteration) as start:
                    if denied:
                        with self.assertRaises(StopIteration):
                            panel.check_file_move('far2l', case, target, None, write_only=True)
                        start.assert_called_once()
                    else:
                        panel.check_file_move('far2l', case, target, None, write_only=True)
                        start.assert_not_called()


if __name__ == '__main__':
    unittest.main()
