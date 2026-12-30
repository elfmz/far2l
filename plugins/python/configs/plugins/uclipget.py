import ctypes
import errno
import logging
import os
import shutil
import stat
import sys
import tempfile
import uuid

import far2lc
from far2l.plugin import PluginBase

log = logging.getLogger(__name__)


def _version(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


def _publish_new(path, target):
    try:
        os.link(path, target)
        return
    except OSError as error:
        if error.errno not in (errno.ENOTSUP, errno.EPERM, errno.ENOSYS):
            raise

    # FAT and exFAT have no hard links. Use a no-replace rename where available.
    libc = ctypes.CDLL(None, use_errno=True)
    src, dst = os.fsencode(path), os.fsencode(target)
    if sys.platform == 'darwin' and hasattr(libc, 'renamex_np'):
        rc = libc.renamex_np(src, dst, 4)  # RENAME_EXCL
    elif sys.platform.startswith('linux') and hasattr(libc, 'renameat2'):
        rc = libc.renameat2(-100, src, -100, dst, 1)  # AT_FDCWD, RENAME_NOREPLACE
    else:
        return _copy_exclusive(path, target)
    if rc:
        code = ctypes.get_errno()
        if code in (errno.ENOTSUP, errno.ENOSYS, errno.EINVAL):
            return _copy_exclusive(path, target)
        raise OSError(code, os.strerror(code))


def _copy_exclusive(path, target):
    # Portable fallback for volumes without hard links or no-replace rename.
    with open(path, 'rb') as reader:
        writer = open(target, 'xb')
        created = None
        try:
            with writer:
                created = os.fstat(writer.fileno())
                shutil.copyfileobj(reader, writer)
                writer.flush()
                if writer.tell() != os.fstat(reader.fileno()).st_size:
                    raise OSError('Incomplete publication')
                os.fsync(writer.fileno())
            if not os.path.samestat(created, os.lstat(target)):
                raise OSError('Destination changed during publication')
        except OSError:
            if created is not None and os.path.samestat(created, os.lstat(target)):
                os.unlink(target)
            raise


def _open_stage(path, target, is_new):
    if not is_new:
        return open(path, 'xb')

    # Create an empty file directly in the target directory to inherit its
    # group and file-only ACLs. Move it into private storage before writing.
    sibling = os.path.join(os.path.dirname(target), '.far2l-new-' + uuid.uuid4().hex)
    stream = open(sibling, 'xb')
    try:
        try:
            os.rename(sibling, path)
        except OSError:
            if os.path.samestat(os.fstat(stream.fileno()), os.lstat(sibling)):
                os.unlink(sibling)
            raise
        if not os.path.samestat(os.fstat(stream.fileno()), os.lstat(path)):
            raise OSError('Staging file changed before copy')
        return stream
    except BaseException:
        stream.close()
        raise


def _copy_access_acl(target, path):
    if sys.platform == 'darwin':
        libc = ctypes.CDLL(None, use_errno=True)
        # COPYFILE_ACL | COPYFILE_NOFOLLOW, without copying data or timestamps.
        if libc.copyfile(os.fsencode(target), os.fsencode(path), None, 1 | (1 << 18) | (1 << 19)):
            code = ctypes.get_errno()
            raise OSError(code, os.strerror(code))
    elif sys.platform.startswith('freebsd'):
        # FreeBSD sys/unistd.h and sys/acl.h define these selectors.
        pc_acl_extended, pc_acl_nfs4 = 59, 64
        acl_access, acl_nfs4 = 2, 4
        if os.pathconf(target, pc_acl_nfs4) > 0:
            kind = acl_nfs4
        elif os.pathconf(target, pc_acl_extended) > 0:
            kind = acl_access
        else:
            return
        libc = ctypes.CDLL(None, use_errno=True)
        libc.acl_get_file.restype = ctypes.c_void_p
        acl = libc.acl_get_file(os.fsencode(target), kind)
        if not acl:
            code = ctypes.get_errno()
            raise OSError(code, os.strerror(code))
        try:
            if libc.acl_set_file(os.fsencode(path), kind, ctypes.c_void_p(acl)):
                code = ctypes.get_errno()
                raise OSError(code, os.strerror(code))
        finally:
            libc.acl_free(ctypes.c_void_p(acl))
    elif sys.platform.startswith('linux'):
        key = 'system.posix_acl_access'
        try:
            acl = os.getxattr(target, key, follow_symlinks=False)
        except OSError as error:
            if error.errno == errno.ENOTSUP:
                return
            if error.errno != errno.ENODATA:
                raise
            # The parent directory may have supplied a default ACL.
            try:
                os.removexattr(path, key)
            except OSError as removal:
                if removal.errno != errno.ENODATA:
                    raise
        else:
            os.setxattr(path, key, acl)


def _copy_file(source, destination):
    original = os.stat(source)
    if not stat.S_ISREG(original.st_mode):
        raise ValueError('Expected a regular file')

    # Preserve an existing symlink to a regular file, including a self-alias.
    target = os.path.realpath(destination)
    try:
        prior = os.stat(destination)
    except FileNotFoundError:
        prior = None
    if prior is not None:
        if os.path.samestat(original, prior):
            return
        if not stat.S_ISREG(prior.st_mode) or not os.access(target, os.W_OK):
            raise PermissionError('Destination is not a writable file')

    # Keep partial contents private and on the destination filesystem. A new
    # file gets the same creation mode and umask as an ordinary open(..., 'wb').
    with tempfile.TemporaryDirectory(dir=os.path.dirname(target), prefix='.far2l-clip-') as staging:
        # Inherited default ACLs can remove the directory search bit.
        os.chmod(staging, 0o700 | (os.stat(staging).st_mode & stat.S_ISGID))
        path = os.path.join(staging, 'data')
        with open(source, 'rb') as reader, _open_stage(path, target, prior is None) as writer:
            if _version(os.fstat(reader.fileno())) != _version(original):
                raise OSError('Source changed before copy')
            shutil.copyfileobj(reader, writer)
            writer.flush()
            # Regular procfs files can report zero bytes but return content.
            if original.st_size and writer.tell() != original.st_size:
                raise OSError('Incomplete copy')
            if prior is not None:
                staged = os.fstat(writer.fileno())
                if (staged.st_uid, staged.st_gid) != (prior.st_uid, prior.st_gid):
                    os.fchown(writer.fileno(), prior.st_uid, prior.st_gid)
                os.fchmod(writer.fileno(), prior.st_mode & 0o777)
                _copy_access_acl(target, path)
            os.fsync(writer.fileno())

        if _version(os.stat(source)) != _version(original) or os.path.realpath(destination) != target:
            raise OSError('Path changed during copy')
        if prior is None:
            # Publication must fail if another writer created this name.
            _publish_new(path, target)
        else:
            if _version(os.lstat(target)) != _version(prior):
                raise OSError('Destination changed during copy')
            os.replace(path, target)


class Plugin(PluginBase):
    label = "Python Clip GET"
    openFrom = ["PLUGINSMENU", 'FILEPANEL']

    def CopyFiles(self, data):
        pwd = self.panel.GetPanelDir()
        for uri in data.rstrip(b'\0').decode('utf8').split('\n'):
            if not uri.startswith('file:///'):
                continue
            source = uri[len('file://'):]  # SET uses raw paths, including trailing CR
            try:
                _copy_file(source, os.path.join(pwd, os.path.basename(source)))
            except (OSError, ValueError) as error:
                # Do not fall back to truncating in place if the directory or
                # ownership rules prevent a safe replacement. Try the next file.
                log.error('Clipboard copy failed (%s)', type(error).__name__)

    def OpenPlugin(self, OpenFrom, Item):
        winport = self.ffi.cast("struct WINPORTDECL *", far2lc.WINPORT())
        clipurifmt = winport.RegisterClipboardFormat("text/uri-list")
        if not clipurifmt:
            log.error('uclipset.ClipboardRegisterFormat.1')
            return
        clipgnofmt = winport.RegisterClipboardFormat("x-special/gnome-copied-files")
        if not clipgnofmt:
            log.error('uclipset.ClipboardRegisterFormat.2')
            return
        if not winport.OpenClipboard(self.ffi.NULL):
            log.error('uclipset.OpenClipboard')
            return
        try:
            data = winport.GetClipboardData(clipurifmt)
            if data is not None:
                nb = winport.ClipboardSize(data)
                result = self.ffi.buffer(self.ffi.cast("PSTR", data), nb)
                self.CopyFiles(bytes(result))
            else:
                data = winport.GetClipboardData(clipgnofmt)
                if data is not None:
                    nb = winport.ClipboardSize(data)
                    result = self.ffi.buffer(self.ffi.cast("PSTR", data), nb)
                    self.CopyFiles(bytes(result))
        except:
            log.exception('uclipset.GetClipboardData')
        finally:
            if not winport.CloseClipboard():
                log.error('uclipset.CloseClipboard')
                return
