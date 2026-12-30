import logging
import os

import far2lc
from far2l.plugin import PluginBase

log = logging.getLogger(__name__)


class Plugin(PluginBase):
    label = "Python Clip SET"
    openFrom = ["PLUGINSMENU", 'FILEPANEL']

    def SetClipboard(self, winport, fmt, text):
        data = text.encode('utf8')
        ptr = winport.ClipboardAlloc(len(data))
        if not ptr:
            return False
        accepted = False
        try:
            self.ffi.memmove(ptr, data, len(data))
            accepted = bool(winport.SetClipboardData(fmt, ptr))
            return accepted
        finally:
            if not accepted:
                winport.ClipboardFree(ptr)

    def OpenPlugin(self, OpenFrom, Item):
        files = []
        pwd = self.panel.GetPanelDir()
        for i in range(self.panel.GetPanelInfo().SelectedItemsNumber):
            pnli, pnlidata = self.panel.GetSelectedPanelItem(i)
            filename = self.f2s(pnli.FindData.lpwszFileName)
            files.append("file://" + os.path.join(pwd, filename))
        if not files:
            return

        uris = "\n".join(files)
        winport = self.ffi.cast("struct WINPORTDECL *", far2lc.WINPORT())
        if not winport.OpenClipboard(self.ffi.NULL):
            log.error('Could not open clipboard')
            return
        try:
            for name, text in (('text/uri-list', uris), ('x-special/gnome-copied-files', "copy\n" + uris)):
                fmt = winport.RegisterClipboardFormat(name)
                if not fmt or not self.SetClipboard(winport, fmt, text):
                    log.error('Could not set clipboard format %s', name)
        finally:
            if not winport.CloseClipboard():
                log.error('Could not close clipboard')
