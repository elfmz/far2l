"""Exercise text and custom formats using an in-memory key file."""
from native_test import ROOT, check, section

backend = 'WinPort/src/Backend/'
api = (ROOT / 'WinPort/src/APIClipboard.cpp').read_text()

check('File clipboard Unicode format availability', r'''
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
#include "WinPort/WinPort.h"
#include "WinPort/src/Backend/Backend.h"
#include <UtfConvert.hpp>
#include "utils/src/base64.cpp"
void Panic(const char*,...) noexcept {abort();}
std::string ToPrefixedHex(uint64_t v,const char*){return std::to_string(v);}
void MB2Wide(const char* ptr,size_t n,std::wstring &dst,bool){dst.assign(ptr,ptr+n);}
void QuoteCmdArgIfNeed(std::string&) {}
''' + api[api.index('static IClipboardBackend'):]+r'''
struct FSClipboardBackend {
    struct Store {
        std::map<std::string,std::string> vals;
        std::string GetString(const char*,const std::string &key){return vals[key];}
        void SetString(const char*,const std::string &key,const char* val){vals[key]=val;}
        void RemoveSection(const char*){vals.clear();}
    } store, *_kfh=&store;
    void OnClipboardEmpty();
    bool OnClipboardIsFormatAvailable(UINT);
    void* OnClipboardSetData(UINT,void*);
    void* OnClipboardGetData(UINT);
};
''' + section(backend+'FSClipboardBackend.cpp', 'void FSClipboardBackend::OnClipboardEmpty',
              'UINT FSClipboardBackend::OnClipboardRegisterFormat') + r'''
int main(){
    signal(SIGPIPE,SIG_IGN); // FarAppMain
    int errors=0;
    void* wide=ClipboardAllocFromZeroTerminatedString(L"abc");
    void* text=ClipboardAllocFromZeroTerminatedString("abc");
    FSClipboardBackend fs;
    for(UINT fmt:{CF_UNICODETEXT,CF_TEXT}) {
        fs.OnClipboardEmpty();
        assert(!fs.OnClipboardIsFormatAvailable(CF_UNICODETEXT));
        assert(fs.OnClipboardSetData(fmt,fmt==CF_TEXT?text:wide));
        if(!fs.OnClipboardIsFormatAvailable(CF_UNICODETEXT)) ++errors;
        assert(fs.OnClipboardIsFormatAvailable(CF_TEXT));
        auto data=fs.OnClipboardGetData(CF_UNICODETEXT);
        assert(data && !wcscmp((wchar_t*)data,L"abc"));
        WINPORT(ClipboardFree)(data);
    }
    fs.OnClipboardEmpty();
    assert(fs.OnClipboardSetData(0xc010,text));
    assert(fs.OnClipboardIsFormatAvailable(0xc010) && !fs.OnClipboardIsFormatAvailable(CF_TEXT));
    WINPORT(ClipboardFree)(wide);
    WINPORT(ClipboardFree)(text);
    assert(!errors && s_pending_clipboard_allocations == 0);
}
''')
