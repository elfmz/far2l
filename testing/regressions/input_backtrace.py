"""Probe the crash report's byte-count contract."""
from native_test import check, section

crash = section('far2l/src/base/SafeMMap.cpp', 'std::vector<char> input_backtrace(', 'FDWriteStr(fd, " 👉 INPUT BACKTRACE')
check('Input trace retry on exact fit', r'''
#include <cassert>
#include <cerrno>
#include <cstring>
#include <pthread.h>
#include <vector>
#include "WinPort/WinPort.h"
static DWORD requested, reads;
DWORD WINPORT(ReadConsoleInputBacktrace)(HANDLE, CHAR *data, DWORD size) {
    assert(++reads <= 2);
    memset(data, 'f', size);
    data[std::min(size, requested) - 1] = 0;
    return requested;
}
void dump(DWORD n) {
    requested = n;
    reads = 0;
''' + crash + r'''
    assert(strlen(input_backtrace.data()) + 1 == n);
    assert(reads == (n > 4096 ? 2 : 1));
}
int main() {
    dump(1);
    dump(4096);
    dump(9001);
}
''')
