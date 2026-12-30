"""Rewrite the source after queuing it but before a worker opens it."""
import sys
from common import check

if sys.platform.startswith('linux'):
    check('Staged bytes and mtime come from the same version', r"""
#define WINPORT_HAVE_SMALL_FILE_COPY
#include "WinPort/src/SmallFileCopy.cpp"
#include <cassert>
#include <fstream>

int main(int, char **argv) {
    assert(chdir(argv[1]) == 0);
    SmallFileCopy pool(2);
    if (!pool.ProbeDestination(".")) {
        puts("SKIP filesystem does not support unnamed staging");
        return 0;
    }
    std::ofstream("source") << "old";
    struct stat scanned{};
    assert(stat("source", &scanned) == 0);
    SmallFileCopy::File job{};
    job.Source = "source";
    job.Name = "dest";
    job.Device = scanned.st_dev;
    job.Inode = scanned.st_ino;
    job.Size = scanned.st_size;
    job.Mode = scanned.st_mode;
    std::vector<SmallFileCopy::File> queue(8, job);
    std::ofstream("source") << "new";
    const timespec times[2] = {{}, {1700000000, 123000000}};
    assert(utimensat(AT_FDCWD, "source", times, 0) == 0);
    struct stat updated{}, copied{};
    assert(stat("source", &updated) == 0 && !SameTime(updated.st_mtim, scanned.st_mtim));
    assert(pool.Stage(".", queue, [] { return false; }));
    assert(pool.Publish(0));
    std::string bytes;
    std::ifstream("dest") >> bytes;
    assert(bytes == "new");
    assert(stat("dest", &copied) == 0 && SameTime(updated.st_mtim, copied.st_mtim));
}
""")
else:
    print('SKIP unnamed staging is Linux-only')
