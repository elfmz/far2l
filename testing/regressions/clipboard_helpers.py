"""Clipboard availability, synchronous failure and payload ownership without a system clipboard."""
import os
from pathlib import Path
import subprocess
import tempfile

from native_test import ROOT, check, section

backend = 'WinPort/src/Backend/'
tty = backend + 'TTY/TTYFar2lClipboardBackend'
sdl = backend + 'SDL/SDLMain.cpp'
api = (ROOT / 'WinPort/src/APIClipboard.cpp').read_text()

check('Clipboard helper and backend failures', r'''
#include <cassert>
#include <csignal>
#include <cstdio>
#include <set>
#include <map>
#include <memory>
#include <mutex>
#include <atomic>
#include <sstream>
#include <utils.h>
enum Fault {OK,OPEN,FLUSH,READ} fault;
#define popen(cmd,mode) (fault==OPEN ? nullptr : (popen)(cmd,mode))
#define fflush(f) (fault==FLUSH ? EOF : (fflush)(f))
#define fread(ptr,size,count,f) (fault==READ ? 0 : (fread)(ptr,size,count,f))
#include "WinPort/src/Backend/ExtClipboardBackend.cpp"
#undef fread
#undef fflush
#undef popen
#include "utils/src/base64.cpp"
void Panic(const char*,...) noexcept {abort();}
std::string ToPrefixedHex(uint64_t v,const char*){return std::to_string(v);}
void MB2Wide(const char* ptr,size_t n,std::wstring &dst,bool){dst.assign(ptr,ptr+n);}
void QuoteCmdArgIfNeed(std::string&) {}
''' + api[api.index('static IClipboardBackend'):]+r'''
struct FSClipboardBackend {
    void *OnClipboardSetData(UINT,void*) {abort();}
    void *OnClipboardGetData(UINT) {abort();}
};
static int sdl_status;
int SDL_SetClipboardText(const char*) {return sdl_status;}
void Wide2MB(const wchar_t* s,std::string& out,bool){out.assign(s,s+wcslen(s));}
struct SDL {
''' + section(sdl, 'void *OnClipboardSetData(UINT', 'void *OnClipboardGetData(UINT').replace(' override','') + r'''
};
struct SDLConsoleBackend {
    std::wstring _text2clip=L"test";
    void CheckPutText2Clip();
};
''' + section(sdl, 'void SDLConsoleBackend::CheckPutText2Clip()', 'void SDLConsoleBackend::UpdateQuickEditOverlay') + r'''
struct StackSerializer {
    int pos=0, status=-1;
    void PopNum(unsigned &value){value=pos++ ? 2 : CF_TEXT;}
    void Pop(unsigned char *dst,size_t n){memset(dst,'a',n);}
    void PushNum(uint64_t) {}
    void PushNum(char out){status=out;}
    void Clear(){}
};
struct VTFar2lExtensios {
    int _clipboard_opens=1;
    std::vector<unsigned char> _clipboard_chunks{'t'};
    uint64_t CalculateDataID(UINT,void*,size_t){return 1;}
    void OnInteract_ClipboardSetData(StackSerializer&);
};
''' + section('far2l/src/vt/VTFar2lExtensios.cpp','void VTFar2lExtensios::OnInteract_ClipboardSetData(',
              'void VTFar2lExtensios::OnInteract_ClipboardGetData(') + r'''
struct Threaded {
    bool StartThread(){return false;}
    void WaitThread(){}
};
struct TTYFar2lClipboardBackend {
''' + section(tty+'.h','class SetDataThread : Threaded','struct CachedData') + r'''
    std::mutex _mtx;
    FSClipboardBackend *_fallback_backend=nullptr;
    std::shared_ptr<SetDataThread> _set_data_thread;
    int opened=0;
    bool OnClipboardOpen(){++opened;return true;}
    void OnClipboardClose(){--opened;}
    bool emptyText=false;
    void *OnClipboardGetData(UINT);
    void *InnerClipboardGetData(UINT format, uint32_t &length) {
        if (format != CF_TEXT || !emptyText) return nullptr;
        length=1;
        return ClipboardAllocFromZeroTerminatedString("");
    }
    void* OnClipboardSetData(UINT,void*);
};
void *TTYFar2lClipboardBackend::SetDataThread::ThreadProc(){abort();}
''' + section(tty+'.cpp','TTYFar2lClipboardBackend::SetDataThread::SetDataThread(',
              'void TTYFar2lClipboardBackend::OnSetDataThreadComplete(') +
      section(tty+'.cpp','void *TTYFar2lClipboardBackend::OnClipboardGetData(',
              'void *TTYFar2lClipboardBackend::InnerClipboardGetData(') + r'''
int main(){
    signal(SIGPIPE,SIG_IGN); // FarAppMain
    int errors=0;
    void* wide=ClipboardAllocFromZeroTerminatedString(L"abc");
    void* text=ClipboardAllocFromZeroTerminatedString("abc");
    TTYFar2lClipboardBackend remote;
    assert(!remote.OnClipboardGetData(CF_UNICODETEXT));
    remote.emptyText=true;
    auto emptyWide=remote.OnClipboardGetData(CF_UNICODETEXT);
    assert(emptyWide && WINPORT(ClipboardSize)(emptyWide)==sizeof(wchar_t));
    assert(!*static_cast<wchar_t *>(emptyWide));
    WINPORT(ClipboardFree)(emptyWide);
    if(remote.OnClipboardSetData(CF_UNICODETEXT,wide) || remote.opened || remote._set_data_thread) ++errors;
    SDL gui;
    for(int status:{-1,0}) {
        sdl_status=status;
        if(bool(gui.OnClipboardSetData(CF_TEXT,text))!=(status==0)) ++errors;
    }
    ExtClipboardBackend consume("sh -c 'cat >/dev/null' fixture");
    ExtClipboardBackend empty("sh -c 'exit 0' fixture");
    for(auto error:{OPEN,FLUSH,READ,OK}) {
        fault=error;
        if(bool(consume.OnClipboardSetData(CF_TEXT,text))!=(error==OK||error==READ)) ++errors;
        auto got=empty.OnClipboardGetData(CF_TEXT);
        if(bool(got)!=(error==OK||error==FLUSH)) ++errors;
        WINPORT(ClipboardFree)(got);
    }
    ExtClipboardBackend failed("sh -c 'exit 1' fixture");
    for(UINT fmt:{CF_UNICODETEXT,CF_TEXT}) {
        assert(!failed.OnClipboardGetData(fmt));
        auto blank=empty.OnClipboardGetData(fmt);
        assert(blank && WINPORT(ClipboardSize)(blank)==(fmt==CF_TEXT ? 1 : sizeof(wchar_t)));
        assert(fmt==CF_TEXT ? !*static_cast<char *>(blank) : !*static_cast<wchar_t *>(blank));
        WINPORT(ClipboardFree)(blank);
    }
    // Exactly one full read buffer is not proof of success. Wait for EOF and exit status.
    for(int status:{0,1}) {
        std::string cmd="sh -c 'printf %02048d 0; exit "+std::to_string(status)+"' fixture";
        ExtClipboardBackend boundary(cmd.c_str());
        auto got=boundary.OnClipboardGetData(CF_UNICODETEXT);
        if(status==0) {
            assert(got && WINPORT(ClipboardSize)(got)==2049*sizeof(wchar_t));
            assert(std::wstring(static_cast<wchar_t *>(got))==std::wstring(2048,L'0'));
            WINPORT(ClipboardFree)(got);
        } else {
            assert(!got);
        }
    }
    // CopyWithHtml offers HTML before text. Ignore this optional format, then accept the text.
    assert(empty.OnClipboardSetData(CF_HTML,text)==text && !empty.OnClipboardGetData(CF_HTML));
    WINPORT(ClipboardFree)(wide);
    WINPORT(ClipboardFree)(text);
    for(int exit_code:{1,0}) {
        // A private child consumes set data or writes partial output before failure.
        std::string cmd="sh -c 'if [ \"$1\" = get ]; then printf abc; else cat >/dev/null; fi; exit "+
            std::to_string(exit_code)+"' fixture";
        ExtClipboardBackend ext(cmd.c_str());
        WinPortClipboard_SetBackend(&ext);
        for(UINT fmt:{CF_UNICODETEXT,CF_TEXT}){
            assert(WINPORT(OpenClipboard)(nullptr));
            void *p=fmt==CF_TEXT?ClipboardAllocFromZeroTerminatedString("abc"):ClipboardAllocFromZeroTerminatedString(L"abc");
            bool sent=WINPORT(SetClipboardData)(fmt,p)!=nullptr;
            if(sent!=(exit_code==0)) ++errors;
            if(!sent) WINPORT(ClipboardFree)(p);
            auto received=WINPORT(GetClipboardData)(fmt);
            if(bool(received)!=(exit_code==0)) ++errors;
            if(received) assert(fmt==CF_TEXT?!strcmp((char*)received,"abc"):!wcscmp((wchar_t*)received,L"abc"));
            assert(WINPORT(CloseClipboard)());
        }
        SDLConsoleBackend{}.CheckPutText2Clip();
        assert(WINPORT(OpenClipboard)(nullptr));
        StackSerializer stk;
        VTFar2lExtensios{}.OnInteract_ClipboardSetData(stk);
        if(stk.status!=(exit_code==0)) ++errors;
        assert(WINPORT(CloseClipboard)());
        WinPortClipboard_SetBackend(nullptr);
    }
    auto large=WINPORT(ClipboardAlloc)(4*1024*1024);
    if(empty.OnClipboardSetData(CF_TEXT,large)) ++errors;
    WINPORT(ClipboardFree)(large);
    fprintf(stderr,"Wrong clipboard results: %d, unclaimed allocations: %zu\n",errors,s_pending_clipboard_allocations.load());
    assert(!errors && s_pending_clipboard_allocations==0);
}
''')


# Run the bundled WSL helper without accessing any clipboard.
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    commands = {
        'wslpath': 'printf "%s" "path with spaces"',
        'cscript.exe': '[ "$3" = "path with spaces" ] || exit 2\ncat',
        'clip.exe': 'cat > received',
    }
    for name, command in commands.items():
        tool = folder / name
        tool.write_text(f'#!/bin/sh\n[ "$FAIL" != "{name}" ] || exit 1\n{command}\n')
        tool.chmod(0o700)

    def invoke(action, payload, fault=''):
        env = dict(os.environ, PATH=tmp + os.pathsep + os.environ['PATH'], FAIL=fault)
        return subprocess.run(['bash', ROOT / 'far2l/bootstrap/wslgclip.sh', action], input=payload,
                              cwd=tmp, env=env, capture_output=True, timeout=5)

    text = 'текст\n\n'
    assert invoke('get', b'', 'cscript.exe').returncode != 0
    assert invoke('get', b'', 'wslpath').returncode != 0
    assert invoke('set', text.encode(), 'clip.exe').returncode != 0
    empty = invoke('get', b'')
    assert empty.returncode == 0 and not empty.stdout
    read = invoke('get', text.encode('utf-16le'))
    assert read.returncode == 0 and read.stdout == text.encode()
    assert invoke('set', text.encode()).returncode == 0
    assert (folder / 'received').read_bytes() == text.encode('utf-16le')
    print('WSL clipboard helper exit status and text round trip passed')
