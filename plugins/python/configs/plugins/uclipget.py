import os
import logging

# Check aliases and open the source before truncating a GNOME paste target.
from shutil import copyfile as _copy_file

import far2lc
from far2l.plugin import PluginBase

log = logging.getLogger(__name__)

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
        if not winport.OpenClipboard(self.ffi.NULL):
            log.error('Could not open clipboard')
            return
        payload = None
        try:
            for name in ('text/uri-list', 'x-special/gnome-copied-files'):
                fmt = winport.RegisterClipboardFormat(name)
                if fmt:
                    data = winport.GetClipboardData(fmt)
                    if data:
                        payload = bytes(self.ffi.buffer(self.ffi.cast("PSTR", data), winport.ClipboardSize(data)))
                        if payload:
                            break
        finally:
            if not winport.CloseClipboard():
                log.error('Could not close clipboard')

        # The clipboard owns data until close. File I/O only uses the private copy.
        if payload:
            try:
                self.CopyFiles(payload)
            except (OSError, ValueError) as error:
                log.error('Clipboard copy failed (%s)', type(error).__name__)
