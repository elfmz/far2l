"""Inject a size query failure."""
from native_test import check, section

check('Hexitor mode changes release only successfully opened replacement handles', r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
using DWORD = unsigned;
using HANDLE = int;
using UINT64 = uint64_t;
enum {INVALID_HANDLE_VALUE = -1, ERROR_SUCCESS = 0};
int opened = 0, closed = 0, error = 0;
void CloseHandle(HANDLE h) {
    // A failed open creates no handle. A failed query must keep handle 1 open.
    assert(error != ENOENT);
    assert(h == (error == EIO ? 2 : 1));
    ++closed;
}
struct file {
    struct Name { const wchar_t* c_str(){return L"sample";} } _name;
    int _handle = 1;
    bool _rw_mode = false;
    UINT64 _size = 5;
    bool is_read_only(const wchar_t*) {return false;}
    void clear_read_only(const wchar_t*) {}
    DWORD open_file(bool write, HANDLE& h) {
        assert(write);
        if (error == ENOENT) return error;
        ++opened; h = 2; return 0;
    }
    DWORD get_file_size(HANDLE h, UINT64& n) {
        assert(h == 2);
        if (error) return error;
        n = 8; return 0;
    }
    void close() {CloseHandle(_handle);}
    DWORD switch_mode();
};
''' + section('plugins/hexitor/src/file.cpp', 'DWORD file::switch_mode()', 'DWORD file::read(') + r'''
int main(){
    file f;
    error = EIO;
    for (int retry = 0; retry < 3; ++retry) {
        assert(f.switch_mode()==EIO && f._handle==1 && !f._rw_mode && f._size==5);
        assert(opened==closed);
    }
    error = ENOENT;
    assert(f.switch_mode()==ENOENT && opened==closed && f._handle==1);
    error = 0;
    assert(f.switch_mode()==0 && f._handle==2 && f._rw_mode && f._size==8 && opened==closed);
}
''')
