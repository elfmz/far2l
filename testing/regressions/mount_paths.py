"""Test mount lookup and Linux table parsing without real mounts."""
from native_test import ROOT, check

code = (ROOT / 'far2l/src/mix/MountInfo.cpp').read_text()
# Exercise the Linux parser even on macOS, with a private table and controlled statfs.
workers = code[code.index('struct Mountpoints :'):code.index('class LocationsMenuExceptions')]
constructor = code[code.index('MountInfo::MountInfo('):code.index('#ifdef __linux__', code.index('MountInfo::MountInfo('))]
parser = code[code.index('// manual parsing mounts'):code.index('#elif defined(__APPLE__)', code.index('// manual parsing mounts'))]
parser = parser.replace('"/etc/mtab"', '"fixture"').replace('parts[2]', 'parts.at(2)')
tail = code[code.index('if (_mountpoints->empty())'):]
check('Mount path components and malformed records', r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <mutex>
#include <unistd.h>
#include <sys/stat.h>
#include <os_call.hpp>
#include <utils.h>
#include "far2l/src/mix/MountInfo.h"

// Path queries never start the location menu workers.
class Threaded {
public:
    virtual ~Threaded() = default;
    virtual void *ThreadProc() = 0;
    bool StartThread(bool) { std::abort(); }
};
struct FDScope {
    int fd;
    FDScope(int f):fd(f){}
    ~FDScope(){if(Valid())close(fd);}
    bool Valid()const{return fd!=-1;}
    operator int()const{return fd;}
};
std::string InMyConfig(const char*,bool){return "missing";}
struct LocationsMenuExceptions{bool Match(const char*){return false;}};
namespace Environment {void UnescapeCLikeSequences(std::string&){}}
struct statfs{
    int f_blocks=12,f_bavail=4,f_bfree=7,f_bsize=1024,f_flags=0,f_flag=0,f_type=0;
    const char* f_fstypename="";
};
int statfs(const char*,struct statfs*){return 0;}
int sdc_statfs(const char*,struct statfs*){return -1;}
struct {int magic;const char* name;} s_fs_magics[]={{0,"unknown"}};
#define DISK_SPACE_QUERY_TIMEOUT_MSEC 0
#define ST_RDONLY 1
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
using DWORD=unsigned;
struct FARString:std::wstring{const wchar_t* CPtr(){return c_str();}};
void ConvertNameToReal(const wchar_t* p,FARString& s){s.assign(p);}
std::string Wide2MB(const wchar_t* p){return std::string(p,p+wcslen(p));}
''' + workers + constructor + parser + tail + r'''
int main(int argc,char** argv){
    assert(!chdir(argv[1]));
    std::ofstream("fixture")<<"tmpfs / rootfs\nremote /data nfs\ntmpfs /data/app tmpfs\n";
    MountInfo mounts;
    assert(mounts.GetFileSystem("/data")=="nfs");
    assert(mounts.GetFileSystem("/data/a")=="nfs");
    assert(mounts.GetFileSystem("/data/app/x")=="tmpfs");
    assert(mounts.GetFileSystemMountPoint(L"/") == "/");
    assert(mounts.GetFileSystemMountPoint(L"/data/app") == "/data/app");
    assert(mounts.GetFileSystemMountPoint(L"/data/app/dir") == "/data/app");
    assert(mounts.GetFileSystemMountPoint(L"/database/a") == "/");
    assert(mounts.GetFileSystem("/data/apple") == "nfs");
    assert(!mounts.IsMultiThreadFriendly("/data/apple"));
    assert(mounts.IsMultiThreadFriendly("/data/app/dir"));
    int errors=0;
    if(mounts.GetFileSystem("/database/a")!="rootfs")++errors;
    if(mounts.GetFileSystemMountPoint(L"/data/apple")!="/data")++errors;
    if(!mounts.IsMultiThreadFriendly("/database/a"))++errors;
    // A longer match can precede its parent. A truncated intervening line
    // must not hide valid records that follow it.
    std::ofstream("fixture")<<"tmpfs /data/app tmpfs\nremote /bad\nremote /data nfs\ntmpfs / rootfs\n";
    MountInfo reversed;
    assert(reversed.Enum().size()==3);
    assert(reversed.GetFileSystem("/data/app/dir")=="tmpfs");
    assert(reversed.GetFileSystemMountPoint(L"/data/apple")=="/data");
    assert(reversed.GetFileSystemMountPoint(L"/bad/file")=="/");
    assert(!reversed.IsMultiThreadFriendly("/data/apple"));
    std::ofstream("fixture")<<"remote /incomplete\ntmpfs / rootfs\n";
    try {
        MountInfo damaged;
        if(damaged.Enum().size()!=1 || damaged.Enum()[0].path!="/")++errors;
    } catch(const std::out_of_range&){++errors;}
    // Without a root record, a sibling must fall back to statfs, not /data.
    std::ofstream("fixture")<<"remote /data nfs\n";
    MountInfo partial;
    assert(partial.GetFileSystem("/database").empty());
    assert(partial.GetFileSystemMountPoint(L"/database").empty());
    assert(partial.IsMultiThreadFriendly("/database"));
    assert(partial.GetFileSystem("/data/")=="nfs");
    std::cerr<<"Incorrect mount results: "<<errors<<std::endl;
    assert(!errors);
}
''')
