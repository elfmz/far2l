"""Close and reopen the file clipboard in a disposable cache directory."""
from native_test import ROOT, check

api = (ROOT / 'WinPort/src/APIClipboard.cpp').read_text()
check('File clipboard Unicode format availability', r'''
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <set>
#include <memory>
#include <mutex>
#include <atomic>
#include <sys/stat.h>
#include <utils.h>
#include "WinPort/src/Backend/FSClipboardBackend.cpp"
#include "utils/src/base64.cpp"
#include "utils/src/KeyFileHelper.cpp"
#include "utils/src/ScopeHelpers.cpp"
#include "utils/src/StrPrintf.cpp"
#include "utils/src/WideMB.cpp"
#include "utils/src/IntStrConv.cpp"
#include "utils/src/FcntlHelpers.cpp"
#include "utils/src/utils.cpp"
#include "utils/src/SharedResource.cpp"

void Panic(const char*, ...) noexcept { std::abort(); }
std::string InMyCache(const char *path, bool) { return path; }
''' + api[api.index('static IClipboardBackend'):] + r'''
int main()
{
    assert(mkdir("sr", 0700) == 0);
    assert(mkdir("sr/fsclip", 0700) == 0);
    FSClipboardBackend fs;
    WinPortClipboard_SetBackend(&fs);
    for (UINT format : {CF_UNICODETEXT, CF_TEXT}) {
        assert(WINPORT(OpenClipboard)(nullptr));
        assert(WINPORT(EmptyClipboard)());
        assert(!WINPORT(IsClipboardFormatAvailable)(CF_UNICODETEXT));
        void *data = format == CF_TEXT
            ? ClipboardAllocFromZeroTerminatedString(u8"тест")
            : ClipboardAllocFromZeroTerminatedString(L"тест");
        assert(data && WINPORT(SetClipboardData)(format, data));
        assert(WINPORT(CloseClipboard)());

        assert(WINPORT(OpenClipboard)(nullptr));
        assert(WINPORT(IsClipboardFormatAvailable)(CF_TEXT));
        assert(WINPORT(IsClipboardFormatAvailable)(CF_UNICODETEXT));
        auto text = static_cast<const wchar_t *>(WINPORT(GetClipboardData)(CF_UNICODETEXT));
        assert(text && !wcscmp(text, L"тест"));
        assert(WINPORT(CloseClipboard)());
    }
    assert(WINPORT(OpenClipboard)(nullptr));
    assert(WINPORT(EmptyClipboard)());
    auto custom = ClipboardAllocFromZeroTerminatedString(u8"тест");
    assert(WINPORT(SetClipboardData)(0xc010, custom));
    assert(WINPORT(IsClipboardFormatAvailable)(0xc010));
    assert(!WINPORT(IsClipboardFormatAvailable)(CF_TEXT));
    assert(WINPORT(CloseClipboard)());
    WinPortClipboard_SetBackend(nullptr);
    assert(s_pending_clipboard_allocations == 0);
}
''')
