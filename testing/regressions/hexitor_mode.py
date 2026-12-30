"""Inject a size query failure."""
from native_test import check, section

check('Hexitor mode changes release only successfully opened replacement handles', r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <initializer_list>
using DWORD = unsigned;
using HANDLE = int;
using UINT64 = uint64_t;
enum {INVALID_HANDLE_VALUE = -1, ERROR_SUCCESS = 0};
int opened = 0, closed = 0, error = 0, queries = 0;
struct LARGE_INTEGER { UINT64 QuadPart; };
bool GetFileSizeEx(HANDLE h, LARGE_INTEGER *size) {
    assert(h == 2);
    ++queries;
    size->QuadPart = error ? 999 : 8;
    return !error;
}
DWORD GetLastError() { return error; }
void CloseHandle(HANDLE h) {
    // A failed open creates no handle. A failed query must keep handle 1 open.
    assert(error != ENOENT);
    assert(h == (error == EIO || closed == 4 ? 2 : 1));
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
        assert(write != _rw_mode);
        if (error == ENOENT) return error;
        ++opened; h = 2; return 0;
    }
    DWORD get_file_size(HANDLE, UINT64&) const;
    void close();
    DWORD switch_mode();
};
''' + section('plugins/hexitor/src/file.cpp', 'DWORD file::get_file_size(', 'DWORD file::set_position(') +
      section('plugins/hexitor/src/file.cpp', 'void file::close()', 'DWORD file::read(') + r'''
int main(){
    for (bool writable : {false, true}) {
        file f;
        f._rw_mode = writable;
        opened = closed = queries = 0;
        error = EIO;
        for (int retry = 1; retry <= 3; ++retry) {
            assert(f.switch_mode() == EIO);
            assert(f._handle == 1 && f._rw_mode == writable && f._size == 5);
            assert(opened == retry && closed == retry);
        }
        error = ENOENT;
        assert(f.switch_mode() == ENOENT);
        assert(queries == 3 && opened == 3 && closed == 3 && f._handle == 1);
        error = 0;
        assert(f.switch_mode() == 0);
        assert(f._handle == 2 && f._rw_mode != writable && f._size == 8);
        assert(queries == 4 && opened == 4 && closed == 4);
        f.close();
        f.close();
        assert(f._handle == INVALID_HANDLE_VALUE && closed == 5);
    }
}
''')
