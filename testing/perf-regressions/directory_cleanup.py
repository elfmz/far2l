"""Fail the Darwin reader allocation after the POSIX stream has opened."""
from common import check, section

api = 'WinPort/src/APIFiles.cpp'
constructor = section(api, '\tstruct UnixFindFile\n', '\t\tbool Next(')
members = section(api, 'return MatchWildcard(name, _mask.c_str());', '\n#ifndef __HAIKU__').split('\n\t\t}\n', 1)[1]

check('Directory stream is closed on normal exit and failed construction', r"""
#include <cassert>
#include <cstdio>
#include <dirent.h>
#include <memory>
#include <string>
#define WINPORT_HAVE_DIRFD_FSTATAT
#define WINPORT_HAVE_GETATTRLISTBULK
using DWORD = unsigned;
constexpr DWORD FIND_FILE_FLAG_ALLOW_UNORDERED = 1, FIND_FILE_FLAG_NO_CUR_UP = 2;
constexpr char GOOD_SLASH = '/';
struct ErrnoSaver {};
int closed = 0;
DIR *sdc_opendir(const char *path) { return opendir(path); }
int sdc_closedir(DIR *d) { ++closed; return closedir(d); }
template<class T> T *os_call_pv(DIR *(*call)(const char *), const char *path) { return call(path); }
int os_call_int(int (*call)(DIR *), DIR *d) { return call(d); }
namespace Sudo { int LocalDirFd(DIR *d) { return dirfd(d); } }
struct DarwinDirReader {
    static std::unique_ptr<DarwinDirReader> Open(int) { throw std::bad_alloc(); }
};
""" + constructor + members + r"""
    std::string _root, _mask;
    DWORD _flags;
};
int main(int, char **argv) {
    { UnixFindFile scan(argv[1], "", 0); assert(scan.IsOpened()); }
    assert(closed == 1);
    try {
        UnixFindFile scan(argv[1], "", FIND_FILE_FLAG_ALLOW_UNORDERED | FIND_FILE_FLAG_NO_CUR_UP);
        assert(false);
    } catch (const std::bad_alloc &) {}
    assert(closed == 2);
}
""")
