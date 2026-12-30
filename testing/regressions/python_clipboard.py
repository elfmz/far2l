"""Run Python Clip SET/GET on disposable panels without loading far2lc or a desktop clipboard."""
import logging
import os
from pathlib import Path
import runpy
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]

URI = 'text/uri-list'
GNOME = 'x-special/gnome-copied-files'


class Null:
    def __bool__(self):
        return False


class Clipboard:
    """CFFI NULL is falsey but distinct from Python None."""
    NULL = Null()

    def __init__(self):
        self.open = False
        self.fail = ''
        self.payload = {}
        self.releases = 0
        self.null_writes = 0
        self.borrowed = []

    def cast(self, kind, value):
        return value

    def memmove(self, destination, source, size):
        if not destination:
            self.null_writes += 1
            raise MemoryError()
        destination[:size] = source

    def buffer(self, data, size):
        return memoryview(data)[:size]

    def OpenClipboard(self, unused):
        self.open = self.fail != 'open'
        return self.open

    def CloseClipboard(self):
        self.open = False
        for data in self.borrowed:
            data[:] = b'\0' * len(data)
        self.borrowed.clear()
        return True

    def RegisterClipboardFormat(self, name):
        return name if self.open or self.fail != 'register-before-open' else 0

    def ClipboardAlloc(self, size):
        return self.NULL if self.fail == 'allocate' else bytearray(size)

    def ClipboardSize(self, data):
        return len(data) if data else 0

    def ClipboardFree(self, data):
        self.releases += 1

    def SetClipboardData(self, fmt, data):
        if self.fail == 'set' or self.fail == fmt:
            return self.NULL
        self.payload[fmt] = data
        return data

    def GetClipboardData(self, fmt):
        if fmt not in self.payload:
            return self.NULL
        data = bytearray(self.payload[fmt])
        self.borrowed.append(data)
        return data


class PythonClipboard(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.left, self.right = self.root/'left', self.root/'right'
        self.left.mkdir()
        self.right.mkdir()
        self.name = 'заметка 1.txt'
        self.source = self.left/self.name
        self.target = self.right/self.name
        self.content = b'abcd' * 70000
        self.source.write_bytes(self.content)
        self.clip = Clipboard()
        modules = {'far2lc': SimpleNamespace(WINPORT=lambda: self.clip),
                   'far2l.plugin': SimpleNamespace(PluginBase=object)}
        with patch.dict(sys.modules, modules):
            self.put = self.load('uclipset', self.left)
            self.get = self.load('uclipget', self.right)
        self.put.OpenPlugin(0, 0)
        self.assertFalse(self.clip.open)

    def load(self, name, directory):
        plugin = runpy.run_path(str(ROOT/'plugins/python/configs/plugins'/(name + '.py')))['Plugin']()
        item = SimpleNamespace(FindData=SimpleNamespace(lpwszFileName=self.name))
        plugin.panel = SimpleNamespace(GetPanelDir=lambda: str(directory),
                                       GetPanelInfo=lambda: SimpleNamespace(SelectedItemsNumber=1),
                                       GetSelectedPanelItem=lambda index: (item, None))
        plugin.f2s = str
        plugin.ffi = self.clip
        return plugin

    def test_roundtrip(self):
        uri = ('file://' + str(self.source)).encode()
        self.assertEqual(self.clip.payload, {URI: uri, GNOME: b'copy\n' + uri})
        self.target.write_bytes(b'old')
        self.target.chmod(0o640)
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)
        self.assertEqual(self.target.stat().st_mode & 0o777, 0o640)
        self.assertFalse(self.clip.open)
        self.assertEqual(self.clip.releases, 0)

    def test_gnome_only(self):
        del self.clip.payload[URI]
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)

    def test_payload_is_owned_after_close(self):
        expected = bytes(self.clip.payload[GNOME])
        self.clip.payload[URI] = b''
        copied = []

        def consume(payload):
            self.assertFalse(self.clip.open)
            self.assertFalse(self.clip.borrowed)
            copied.append(payload)

        self.get.CopyFiles = consume
        self.get.OpenPlugin(0, 0)
        self.assertEqual(copied, [expected])

    def test_gnome_source_alias(self):
        del self.clip.payload[URI]
        os.link(self.source, self.target)
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.source.read_bytes(), self.content)
        self.assertTrue(self.target.samefile(self.source))

    def test_gnome_missing_source(self):
        del self.clip.payload[URI]
        self.target.write_bytes(b'prior')
        self.source.unlink()
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), b'prior')

    def test_gnome_same_panel(self):
        del self.clip.payload[URI]
        self.get.panel.GetPanelDir = self.put.panel.GetPanelDir
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.source.read_bytes(), self.content)
        self.assertFalse(self.clip.open)

    def test_register_in_session(self):
        self.clip.payload.clear()
        self.clip.fail = 'register-before-open'
        self.put.OpenPlugin(0, 0)
        self.assertEqual(set(self.clip.payload), {URI, GNOME})
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)

    def test_refuse_one_format(self):
        for fmt, accepted in ((URI, GNOME), (GNOME, URI)):
            with self.subTest(format=fmt):
                self.clip.payload.clear()
                self.clip.releases = 0
                self.clip.fail = fmt
                self.put.OpenPlugin(0, 0)
                self.assertEqual(self.clip.releases, 1)
                self.assertEqual(set(self.clip.payload), {accepted})
                self.get.OpenPlugin(0, 0)
                self.assertEqual(self.target.read_bytes(), self.content)
                self.assertFalse(self.clip.open)
                self.target.unlink()

    def test_empty_selection_keeps_clipboard(self):
        old = dict(self.clip.payload)
        self.put.panel.GetPanelInfo = lambda: SimpleNamespace(SelectedItemsNumber=0)
        self.put.OpenPlugin(0, 0)
        self.assertEqual(self.clip.payload, old)

    def test_refused(self):
        for fault in ('open', 'allocate', 'set'):
            with self.subTest(fault=fault):
                self.clip.fail = fault
                self.clip.payload.clear()
                self.put.OpenPlugin(0, 0)
                self.assertFalse(self.clip.open)
                self.assertFalse(self.clip.payload)
                self.assertEqual(self.clip.null_writes, 0)
                self.assertEqual(self.clip.releases, 2 if fault == 'set' else 0)


if __name__ == '__main__':
    logging.disable(logging.CRITICAL)
    unittest.main()
