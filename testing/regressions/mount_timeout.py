"""Test early and late capacity results without real mounts."""
from native_test import ROOT, check

code = (ROOT / 'far2l/src/mix/MountInfo.cpp').read_text()
# Exercise the Linux parser even on macOS, with a private table and controlled statfs.
workers = code[code.index('struct Mountpoints :'):code.index('class LocationsMenuExceptions')]
constructor = code[code.index('MountInfo::MountInfo('):code.index('#ifdef __linux__', code.index('MountInfo::MountInfo('))]
parser = code[code.index('// manual parsing mounts'):code.index('#elif defined(__APPLE__)', code.index('// manual parsing mounts'))]
parser = parser.replace('"/etc/mtab"', '"fixture"')
tail = code[code.index('if (_mountpoints->empty())'):]
check('Late capacity results after menu timeout', r'''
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

// Dispatch the same worker body synchronously before or after the constructor deadline.
static bool delayed=false, failStart=false;
class Threaded {
    static inline std::vector<Threaded*> pending;
public:
    virtual ~Threaded()=default;
    virtual void* ThreadProc()=0;
    bool StartThread(bool){
        if(failStart) return false;
        if(delayed)pending.push_back(this);
        else {ThreadProc();delete this;}
        return true;
    }
    static void complete(){for(auto p:pending){p->ThreadProc();delete p;} pending.clear();}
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
static int available=4;
int statfs(const char*,struct statfs *out){out->f_bavail=available;return 0;}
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
    int errors=0;
    // A failed launch must balance its pending count before the next menu.
    failStart=true;
    auto points = std::make_shared<Mountpoints>();
    points->resize(1);
    auto worker = new ThreadedStatFS(points, 0);
    assert(points->pending.cnt == 1 && s_mount_info_threads.load() == 1);
    worker->Start(); // self-deletes on launch failure
    assert(points->pending.cnt == 0 && s_mount_info_threads.load() == 0);
    MountInfo failed(true);
    assert(failed.Enum().size()==3 && s_mount_info_threads.load()==0);
    for(const auto &mount : failed.Enum()) assert(mount.bad && !mount.total);
    failStart=false;
    MountInfo fast(true);
    assert(!fast.Enum()[0].bad && fast.Enum()[0].total==12*1024);
    delayed=true;
    MountInfo slow(true);
    assert(slow.Enum()[0].bad && s_mount_info_threads.load()==3);
    Threaded::complete();
    assert(s_mount_info_threads.load()==0);
    for(const auto &mount : slow.Enum()) {
        if(!mount.bad || mount.total || mount.free_ || mount.avail) ++errors;
    }
    // A dismissed menu must not publish into a later menu or keep its counters busy.
    {
        MountInfo dismissed(true);
        assert(s_mount_info_threads.load()==3);
    }
    delayed=false;
    MountInfo reopened(true);
    assert(!reopened.Enum()[0].bad && reopened.Enum()[0].avail==4*1024);
    assert(s_mount_info_threads.load()==3);
    available=1;
    Threaded::complete();
    assert(s_mount_info_threads.load()==0);
    assert(!reopened.Enum()[0].bad && reopened.Enum()[0].avail==4*1024);
    std::cerr<<"Incorrect mount results: "<<errors<<std::endl;
    assert(!errors);
}
''')
