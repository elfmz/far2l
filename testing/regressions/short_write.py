from native_test import check, section

check('WriteAll retries only remaining bytes', r'''
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <unistd.h>
#include <string>

std::string stored;
size_t available = 6;
ssize_t simulate(int, const void *buf, size_t count)
{
    assert(count <= available - stored.size());
    if (stored.empty()) count = std::min<size_t>(3, count);
    stored.append(static_cast<const char *>(buf), count);
    return count;
}
#define write simulate
''' + section('utils/src/utils.cpp', 'size_t WriteAll(', 'size_t ReadAll(') + r'''
#undef write
int main()
{
    for (size_t chunk : {size_t(-1), size_t(4)}) {
        stored.clear();
        assert(WriteAll(0, "abcdef", 6, chunk) == 6);
        assert(stored == "abcdef");
    }
}
''')
