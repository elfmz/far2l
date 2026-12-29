import logging
import os
import shutil
import stat
import tempfile

import far2lc
from far2l.plugin import PluginBase

log = logging.getLogger(__name__)


def _version(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns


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
        path = os.path.join(staging, 'data')
        with open(source, 'rb') as reader, open(path, 'xb') as writer:
            if _version(os.fstat(reader.fileno())) != _version(original):
                raise OSError('Source changed before copy')
            shutil.copyfileobj(reader, writer)
            writer.flush()
            if writer.tell() != original.st_size:
                raise OSError('Incomplete copy')
            if prior is not None:
                staged = os.fstat(writer.fileno())
                if (staged.st_uid, staged.st_gid) != (prior.st_uid, prior.st_gid):
                    os.fchown(writer.fileno(), prior.st_uid, prior.st_gid)
                os.fchmod(writer.fileno(), prior.st_mode & 0o777)
            os.fsync(writer.fileno())

        if _version(os.stat(source)) != _version(original) or os.path.realpath(destination) != target:
            raise OSError('Path changed during copy')
        if prior is None:
            # Publication must fail if another writer created this name.
            os.link(path, target)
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
            source = uri[len('file://'):].rstrip('\r')
            _copy_file(source, os.path.join(pwd, os.path.basename(source)))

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
