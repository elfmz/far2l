"""Run Python Clip SET/GET on disposable panels without loading far2lc or a desktop clipboard."""
import ctypes
import errno
import logging
import os
from pathlib import Path
import runpy
import sys
import subprocess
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
        if self.fail == 'set':
            return self.NULL
        self.payload[fmt] = data
        return data

    def GetClipboardData(self, fmt):
        return self.payload.get(fmt, self.NULL)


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

    def test_same_file(self):
        self.get.panel.GetPanelDir = self.put.panel.GetPanelDir
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.source.read_bytes(), self.content)

    def test_alias(self):
        os.link(self.source, self.target)
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.source.read_bytes(), self.content)
        self.assertTrue(self.target.samefile(self.source))

    def test_symlink(self):
        self.target.symlink_to(self.source)
        self.get.OpenPlugin(0, 0)
        self.assertTrue(self.target.is_symlink())
        self.assertEqual(self.source.read_bytes(), self.content)
        other = self.root/'existing'
        other.write_bytes(b'old')
        self.target.unlink()
        self.target.symlink_to(other)
        self.get.OpenPlugin(0, 0)
        self.assertTrue(self.target.is_symlink())
        self.assertEqual(other.read_bytes(), self.content)

    def test_trailing_carriage_return(self):
        selected = self.left / 'name\r'
        selected.write_bytes(b'selected')
        (self.left / 'name').write_bytes(b'different')
        (self.right / 'name').write_bytes(b'prior')
        self.get.CopyFiles(('file://' + str(selected)).encode())
        self.assertEqual((self.right / 'name\r').read_bytes(), b'selected')
        self.assertEqual((self.right / 'name').read_bytes(), b'prior')

    def test_missing_source(self):
        self.source.unlink()
        self.target.write_bytes(b'prior')
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), b'prior')
        self.target.unlink()
        self.get.OpenPlugin(0, 0)
        self.assertFalse(self.target.exists())

    def test_interrupted_copy(self):
        for fault in ('full', 'source', 'target', 'created'):
            with self.subTest(fault=fault):
                self.target.unlink(missing_ok=True)
                self.source.write_bytes(self.content)
                if fault != 'created':
                    self.target.write_bytes(b'prior')
                real_open = open

                def opening(path, mode, **kwargs):
                    f = real_open(path, mode, **kwargs)
                    if fault == 'full' and mode in ('wb', 'xb'):
                        original_write = f.write

                        def write(data):
                            original_write(data[:2])
                            raise OSError(errno.ENOSPC, 'injected')

                        f.write = write
                    if mode == 'rb' and fault != 'full':
                        original = f.read

                        def read(size):
                            chunk = original(size)
                            if chunk and f.tell() == len(chunk):
                                changing = self.source if fault == 'source' else self.target
                                changing.unlink(missing_ok=True)
                                changing.write_bytes(b'new')
                            return chunk
                        f.read = read
                    return f

                with patch('builtins.open', opening):
                    self.get.OpenPlugin(0, 0)
                expected = b'new' if fault in ('target', 'created') else b'prior'
                self.assertEqual(self.target.read_bytes(), expected)
                self.assertEqual(list(self.right.iterdir()), [self.target])
                self.assertFalse(self.clip.open)

    @unittest.skipUnless(sys.platform in ('linux', 'darwin'), 'requires an exclusive rename')
    def test_without_hard_links(self):
        publish = self.get.CopyFiles.__globals__['_publish_new']
        with patch('os.link', side_effect=OSError(errno.ENOTSUP, 'no links')):
            self.get.OpenPlugin(0, 0)
            self.assertEqual(self.target.read_bytes(), self.content)
            with self.assertRaises(FileExistsError):
                publish(self.source, self.target)
            self.assertEqual(self.source.read_bytes(), self.content)

    @unittest.skipUnless(sys.platform == 'darwin', 'uses macOS access control lists')
    def test_acl_survives_replacement(self):
        self.target.write_bytes(b'prior')
        subprocess.run(['chmod', '+a', 'everyone deny execute', self.target], check=True)

        def acl():
            return subprocess.check_output(['ls', '-le', self.target]).splitlines()[1:]

        prior = acl()
        self.assertTrue(prior)
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)
        self.assertEqual(acl(), prior)

    def test_without_atomic_creation(self):
        publish = self.get.CopyFiles.__globals__['_publish_new']
        with patch.object(sys, 'platform', 'freebsd14'), patch.object(ctypes, 'CDLL', return_value=object()), \
                patch('os.link', side_effect=OSError(errno.ENOTSUP, 'links')):
            # An interrupted second copy to the public path used to leave partial data.
            with patch('shutil.copyfileobj', side_effect=KeyboardInterrupt):
                with self.assertRaises(OSError) as caught:
                    publish(self.source, self.target)
            self.assertEqual(caught.exception.errno, errno.ENOTSUP)
            self.assertFalse(self.target.exists())
            self.target.write_bytes(b'other writer')
            with self.assertRaises(OSError):
                publish(self.source, self.target)
            self.assertEqual(self.target.read_bytes(), b'other writer')

    def test_freebsd_exclusive_rename(self):
        def rename(old_dir, old, new_dir, new, flags):
            self.assertEqual((old_dir, new_dir, flags), (-100, -100, 1))
            self.assertEqual(Path(os.fsdecode(old)).read_bytes(), self.content)
            self.assertFalse(os.path.lexists(new))
            os.rename(old, new)
            return 0
        with patch.object(sys, 'platform', 'freebsd15'), patch.object(ctypes, 'CDLL', return_value=SimpleNamespace(renameat2=rename)), \
                patch('os.link', side_effect=OSError(errno.ENOTSUP, 'links')):
            self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)
        self.assertEqual(self.source.read_bytes(), self.content)

    def test_exclusive_rename_refused(self):
        # The libc entry point can exist even when a volume rejects the flag.
        publish = self.get.CopyFiles.__globals__['_publish_new']
        libc = SimpleNamespace(renameat2=lambda *args: -1)
        for code in (errno.ENOTSUP, errno.EINVAL, errno.ENOSYS, errno.EEXIST):
            with self.subTest(code=code), patch.object(sys, 'platform', 'linux'), \
                    patch.object(ctypes, 'CDLL', return_value=libc), patch.object(ctypes, 'get_errno', return_value=code), \
                    patch('os.link', side_effect=OSError(errno.ENOTSUP, 'links')):
                if code == errno.EEXIST:
                    self.target.write_bytes(b'other writer')
                with self.assertRaises(OSError) as caught:
                    publish(self.source, self.target)
                self.assertEqual(caught.exception.errno, code)
                if code == errno.EEXIST:
                    self.assertEqual(self.target.read_bytes(), b'other writer')
                else:
                    self.assertFalse(self.target.exists())
                self.assertEqual(self.source.read_bytes(), self.content)

    def test_replacement_starts_private(self):
        self.target.write_bytes(b'prior')
        self.target.chmod(0o640)
        if sys.platform == 'darwin':
            subprocess.run(['chmod', '+a', 'everyone allow readattr,directory_inherit,only_inherit',
                            self.right], check=True)

        def copy(reader, writer):
            self.assertEqual(os.fstat(writer.fileno()).st_mode & 0o777, 0o600)
            if sys.platform == 'darwin':
                directory = Path(writer.name).parent
                self.assertNotIn(b'everyone', subprocess.check_output(['ls', '-lde', directory]))
            writer.write(reader.read())

        old = os.umask(0o022)
        try:
            with patch('shutil.copyfileobj', side_effect=copy) as stream:
                self.get.CopyFiles(self.clip.payload[URI])
                stream.assert_called_once()
        finally:
            os.umask(old)
        self.assertEqual(self.target.stat().st_mode & 0o777, 0o640)
        self.assertEqual(self.target.read_bytes(), self.content)

    def test_interrupted_staging(self):
        def interrupt(reader, writer):
            writer.write(reader.read(2))
            writer.flush()
            self.assertFalse(self.target.exists())
            raise KeyboardInterrupt
        with patch('shutil.copyfileobj', side_effect=interrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.get.CopyFiles(self.clip.payload[URI])
        self.assertEqual(list(self.right.iterdir()), [])
        self.assertEqual(self.source.read_bytes(), self.content)

    @unittest.skipUnless(sys.platform == 'darwin', 'uses macOS access control lists')
    def test_new_file_inherits_file_only_acl(self):
        subprocess.run(['chmod', '+a', 'everyone deny execute,file_inherit,only_inherit', self.right], check=True)
        self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)
        acl = subprocess.check_output(['ls', '-le', self.target])
        self.assertIn(b'everyone', acl)
        self.assertIn(b'deny execute', acl)

    def test_zero_reported_size(self):
        real_stat = os.stat

        def proc_stat(st):
            return SimpleNamespace(**{key: (0 if key == 'st_size' else getattr(st, key))
                                     for key in ('st_size', 'st_mode', 'st_dev', 'st_ino',
                                                 'st_mtime_ns', 'st_ctime_ns')})

        def stat_path(name, *args, **kwargs):
            st = real_stat(name, *args, **kwargs)
            return proc_stat(st) if os.fspath(name) == str(self.source) else st

        real_fstat = os.fstat
        def stat_fd(fd):
            st = real_fstat(fd)
            return proc_stat(st) if st.st_ino == real_stat(self.source).st_ino else st

        with patch('os.stat', stat_path), patch('os.fstat', stat_fd):
            self.get.OpenPlugin(0, 0)
        self.assertEqual(self.target.read_bytes(), self.content)

    def test_metadata_failure_and_next_file(self):
        self.target.write_bytes(b'prior')
        later = self.left / 'later'
        later.write_bytes(b'second')
        files = ('file://' + str(self.source) + '\nfile://' + str(later)).encode()
        def denied(*args):
            raise PermissionError(errno.EPERM, 'cannot preserve ACL')
        with patch.dict(self.get.CopyFiles.__globals__, _copy_access_acl=denied):
            self.get.CopyFiles(files)
        self.assertEqual(self.target.read_bytes(), b'prior')
        self.assertEqual((self.right / 'later').read_bytes(), b'second')

    def test_save_at_publication(self):
        # A concurrent editor saves after the last version check.
        self.target.write_bytes(b'old')
        other = self.left / 'draft'
        other.write_bytes(b'concurrent')
        module = self.get.CopyFiles.__globals__
        rename = module['_rename_atomic']

        def saving(path, target, exchange):
            self.assertTrue(exchange)
            os.replace(other, target)
            rename(path, target, exchange)

        with patch.dict(module, _rename_atomic=saving):
            self.get.CopyFiles(self.clip.payload[URI])
        self.assertEqual(self.source.read_bytes(), self.content)
        self.assertEqual(self.target.read_bytes(), self.content)
        copies = list(self.right.glob('.far2l-clip-*/data'))
        self.assertEqual(len(copies), 1)
        self.assertEqual(copies[0].read_bytes(), b'concurrent')

    @unittest.skipUnless(sys.platform == 'darwin', 'uses macOS access control lists')
    def test_acl_updated_during_save(self):
        self.target.write_bytes(b'prior')
        self.target.chmod(0o640)
        module = self.get.CopyFiles.__globals__
        rename = module['_rename_atomic']

        def update_acl(path, target, exchange):
            subprocess.run(['chmod', '+a', 'everyone deny execute', target], check=True)
            rename(path, target, exchange)
            self.assertEqual(self.target.stat().st_mode & 0o777, 0o600)

        with patch.dict(module, _rename_atomic=update_acl):
            self.get.CopyFiles(self.clip.payload[URI])
        self.assertEqual(self.target.read_bytes(), self.content)
        self.assertEqual(self.target.stat().st_mode & 0o777, 0o640)
        self.assertIn(b'deny execute', subprocess.check_output(['ls', '-le', self.target]))

    def test_interruption_after_exchange(self):
        self.target.write_bytes(b'prior')
        module = self.get.CopyFiles.__globals__
        rename = module['_rename_atomic']

        def interrupt(path, target, exchange):
            rename(path, target, exchange)
            raise KeyboardInterrupt

        with patch.dict(module, _rename_atomic=interrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.get.CopyFiles(self.clip.payload[URI])
        self.assertEqual(self.target.read_bytes(), self.content)
        self.assertEqual([p.read_bytes() for p in self.right.glob('.far2l-clip-*/data')], [b'prior'])

    def test_exchange_unavailable(self):
        self.target.write_bytes(b'prior')
        with patch.object(ctypes, 'CDLL', return_value=object()), patch.object(sys, 'platform', 'other'):
            self.get.CopyFiles(self.clip.payload[URI])
        self.assertEqual(self.target.read_bytes(), b'prior')
        self.assertEqual(list(self.right.iterdir()), [self.target])

    def test_commit_failure(self):
        for fault in ('link', 'fsync'):
            with self.subTest(fault=fault):
                if fault != 'link':
                    self.target.write_bytes(b'prior')
                with patch('os.' + fault, side_effect=OSError(errno.EIO, 'injected')):
                    self.get.OpenPlugin(0, 0)
                if fault == 'link':
                    self.assertFalse(self.target.exists())
                else:
                    self.assertEqual(self.target.read_bytes(), b'prior')
                    self.target.unlink()
                self.assertEqual(list(self.right.iterdir()), [])

if __name__ == '__main__':
    logging.disable(logging.CRITICAL)
    unittest.main()
