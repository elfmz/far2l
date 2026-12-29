import os
import logging

import far2lc
from far2l.plugin import PluginBase

log = logging.getLogger(__name__)

class Plugin(PluginBase):
    label = "Python Clip GET"
    openFrom = ["PLUGINSMENU", 'FILEPANEL']

    def CopyFiles(self, data):
        pwd = self.panel.GetPanelDir()
        data = data.decode('utf8')
        log.debug(f'copyfiles: {data}')
        prefix = 'file://'
        for uri in data.split('\n'):
            if uri[:len(prefix)] != prefix:
                continue
            fqname = uri[len(prefix):]
            fname = fqname.split('/')[-1]
            dqname = os.path.join(pwd, fname)
            log.debug(f'CopyFile: {fqname} -> {dqname}')
            with open(dqname, 'wb') as fo:
                with open(fqname, 'rb') as fi:
                    while True:
                        rec = fi.read(4096)
                        if not rec:
                            break
                        fo.write(rec)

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
