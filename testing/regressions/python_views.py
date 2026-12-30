"""Offline viewer dispatch and failure cleanup. No real user profile or media required."""
import configparser
from pathlib import Path
import sys
import tempfile
from types import ModuleType, SimpleNamespace as NS
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]


def module(name, **symbols):
    obj = ModuleType(name)
    obj.__dict__.update(symbols)
    sys.modules[name] = obj
    return obj


def load(name, file):
    mod = module(name)
    mod.__package__ = name.rpartition('.')[0]
    exec(compile(file.read_bytes(), str(file), 'exec'), mod.__dict__)
    return mod


def builder(*args, **kwargs):
    return NS(build_nobox=lambda *a: NS(hDlg=1))


def fail(*args):
    raise ValueError('injected')


def verify(home):
    base = ROOT / 'plugins/python/configs'
    plugins = base / 'plugins'
    caps = NS(PixPerCell=NS(X=4, Y=8), Caps=1)
    port = NS(GetConsoleImageCaps=lambda *a: True)
    def allocate(kind, *args):
        if kind == 'WinportGraphicsInfo *':
            return caps
        if kind == 'SMALL_RECT *' and args:
            return NS(Right=args[0][2], Bottom=args[0][3])
        return NS()

    ffi = NS(NULL=None, string=lambda x: x, cast=lambda t, x: x, sizeof=lambda *a: 1,
             new=allocate,
             callback=lambda *a: lambda fn: fn)
    contexts = 'DISKMENU PLUGINSMENU FINDLIST SHORTCUT COMMANDLINE EDITOR VIEWER FILEPANEL DIALOG'
    ffic = NS(**{'OPEN_' + k: i for i, k in enumerate(contexts.split())},
              FDLG_NODRAWSHADOW=1, FDLG_NODRAWPANEL=2, DIF_CENTERGROUP=4)
    module('far2l')
    module('far2lc', GetPluginsIni=lambda: str(home / 'plugins.ini'), WINPORT=lambda: port)
    module('far2l.far2lpanel', Panel=lambda p: NS(
        GetCurrentPanelItem=lambda: (NS(FindData=NS(lpwszFileName='fixture')), None),
        GetPanelDir=lambda: str(home)))
    load('far2l.plugin', base / 'plug/far2l/plugin.py')
    module('far2l.far2leditor', Editor=lambda p: NS(GetFileName=lambda: 'fixture'))
    module('far2l.far2lcffi', ffi=ffi, ffic=ffic)
    widgets = 'Spacer TEXT BUTTON USERCONTROL HLine HSizer VSizer DialogBuilder'
    module('far2l.fardialogbuilder', **{k: builder for k in widgets.split()})
    image = Mock()
    module('PIL', Image=image)
    module('pdfium')
    module('pdfium.pdfium', PDFium=None)
    mgr = load('far2l.pluginmanager', base / 'plug/far2l/pluginmanager.py')
    img = load('uimgimage', plugins / 'uimgimage.py')
    pdf = load('uimgpdf', plugins / 'uimgpdf.py')
    manager = mgr.PluginManager()
    manager.info = NS(DialogRun=fail, DialogFree=Mock())
    manager.ffi, manager.ffic, manager.Message = ffi, ffic, Mock()
    mgr.handle_exception = Mock()
    img.log = Mock()
    pdf.log = Mock()
    image.open.side_effect = OSError('unsupported')
    for mod in (img, pdf):
        other = Mock(return_value=object())
        manager.plugins = [mod, NS(Plugin=NS(OpenFilePlugin=other))]
        manager.OpenFilePlugin('unsupported', None, 0, 0)
        assert other.call_count == 1 and not mgr.handle_exception.called, mod.__name__
    other = Mock(return_value=object())
    manager.plugins = [img, NS(Plugin=NS(OpenFilePlugin=other))]
    image.open.side_effect = RuntimeError('oversized image')
    manager.OpenFilePlugin('oversized', None, 0, 0)
    assert other.call_count == 1 and not mgr.handle_exception.called
    image.open.side_effect = None
    other.reset_mock()
    panels = dict(manager.openplugins)
    with patch.object(img.Plugin, 'View', return_value=True):
        assert manager.OpenFilePlugin('supported', None, 0, 0) == -2
    assert not other.called and manager.openplugins == panels
    image.open.return_value.close.reset_mock()
    manager.plugins = [img]
    opened = image.open.return_value
    with patch.object(img.Plugin, 'View', fail):
        manager.OpenPlugin(1, 0)
    assert opened.close.call_count == 1
    assert img.log.exception.called or mgr.handle_exception.called
    manager.plugins = [pdf]
    assert manager.pluginGetFrom(5, 0) is pdf
    pdf.Plugin.GetFarRect = lambda self: NS(Right=80, Bottom=25, Top=0, Left=0)
    pdf.Plugin(None, manager.info, ffi, ffic).View('no-backend')
    doc = Mock()
    pdf.PDFium = lambda: NS(document=lambda *a: doc)
    manager.OpenPlugin(1, 0)
    assert manager.info.DialogFree.call_count == 1 and doc.close.call_count == 1
    page = doc.Page.return_value
    page.width.side_effect = ValueError('bad width')
    try:
        pdf.Plugin(None, manager.info, ffi, ffic).PageToImage(doc, 10, 10, 0)
    except ValueError:
        pass
    assert page.close.call_count == 1
    # Resize tears down the old dialog. Render the same page at the new size.
    for i, event in enumerate(('DN_ENTERIDLE', 'DN_INITDIALOG', 'DN_CLOSE', 'DN_BTNCLICK', 'DN_KEY',
                               'DN_MOUSECLICK', 'DN_MOUSEEVENT', 'DN_RESIZECONSOLE', 'DN_DRAGGED'), 1):
        setattr(ffic, event, i)
    ffic.DM_CLOSE = 1
    manager.info.DefDlgProc = manager.info.SendDlgMessage = lambda *a: 0
    port.SetConsoleImage, port.DeleteConsoleImage = Mock(), Mock()
    callbacks = []

    def prompt(plugin, callback, *args, **kwargs):
        callbacks.append(callback)
        return builder()

    def run(handle):
        cb = callbacks[-1]
        cb(handle, ffic.DN_ENTERIDLE, 0, 0)
        if len(callbacks) == 1:
            cb(handle, ffic.DN_RESIZECONSOLE, 0, 0)
        cb(handle, ffic.DN_CLOSE, 0, 0)
        return 999 if len(callbacks) == 1 else 0

    manager.info.DialogRun = run
    pdf.DialogBuilder = prompt
    pdf.Plugin.GetFarRect = lambda self: NS(Right=120 if callbacks else 80, Bottom=25, Top=0, Left=0)
    pdf.Plugin.PageToImage = Mock(return_value=1)
    manager.OpenPlugin(1, 0)
    assert [c.args[1:] for c in pdf.Plugin.PageToImage.call_args_list] == [(320, 192, 0), (480, 192, 0)]
    assert port.SetConsoleImage.call_count == port.DeleteConsoleImage.call_count == 2
    assert manager.info.DialogFree.call_count == 3 and doc.close.call_count == 2
    # Deliver a page key before the replacement dialog gets its first idle event.
    for i, key in enumerate(('KEY_LEFT', 'KEY_UP', 'KEY_RIGHT', 'KEY_DOWN', 'KEY_ENTER',
                             'KEY_ESC', 'KEY_PGUP', 'KEY_PGDN'), 1):
        setattr(ffic, key, i)
    doc.PageCount.return_value = 3
    for key, expected in ((ffic.KEY_PGDN, 1), (ffic.KEY_PGUP, 2)):
        callbacks.clear()
        pdf.Plugin.PageToImage.reset_mock()

        def run_with_key(handle):
            if len(callbacks) == 2:
                callbacks[-1](handle, ffic.DN_KEY, 0, key)
            return run(handle)

        manager.info.DialogRun = run_with_key
        manager.OpenPlugin(1, 0)
        pages = [c.args[-1] for c in pdf.Plugin.PageToImage.call_args_list]
        assert pages == [0, expected], pages
    # DialogFree does not send DN_CLOSE when DialogRun raises after drawing.
    img.DialogBuilder = prompt
    img.Plugin.GetFarRect = pdf.Plugin.GetFarRect
    opened.resize.return_value.convert.return_value.tobytes.return_value = b'rgb'
    for mod in (img, pdf):
        for close, accepted in ((True, True), (False, True), (True, False), (False, False)):
            callbacks.clear()
            port.SetConsoleImage.return_value = accepted
            manager.info.DialogFree.reset_mock()
            port.SetConsoleImage.reset_mock()
            port.DeleteConsoleImage.reset_mock()

            def run_once(handle):
                callback = callbacks[-1]
                callback(handle, ffic.DN_ENTERIDLE, 0, 0)
                if not close:
                    raise ValueError('injected after rendering')
                callback(handle, ffic.DN_CLOSE, 0, 0)
                return 0

            manager.info.DialogRun = run_once
            manager.plugins = [mod]
            manager.OpenPlugin(1, 0)
            port.SetConsoleImage.assert_called_once()
            if accepted:
                port.DeleteConsoleImage.assert_called_once_with(ffi.NULL, port.SetConsoleImage.call_args.args[1])
            else:
                port.DeleteConsoleImage.assert_not_called()
            manager.info.DialogFree.assert_called_once()
    # A supported file still needs the next handler if the backend rejects the image.
    port.SetConsoleImage.return_value = False
    other = Mock(return_value=object())
    manager.plugins = [img, NS(Plugin=NS(OpenFilePlugin=other))]
    manager.info.DialogRun = run
    callbacks.clear()
    port.SetConsoleImage.reset_mock()
    manager.OpenFilePlugin('rejected', None, 0, 0)
    assert port.SetConsoleImage.called
    other.assert_called_once()
    config = configparser.ConfigParser()
    config.read(plugins / 'plugins.ini')
    assert all(name in config['plugins'] for name in ('uimgimage', 'uimgpdf'))


with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules):
    verify(Path(tmp))
print('Python viewer fallback and deterministic release: PASS')
