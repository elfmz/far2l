"""Failed writes preserve the previous legacy registry value."""
from native_test import ROOT, section, check
reg='WinPort/src/APIRegistry.cpp'
lock = section(reg,'class RegistryKeyLock', 'static std::string HKDir(') if 'class RegistryKeyLock' in (ROOT/reg).read_text() else ''
src = (section(reg,'void RegEscape(', 'void RegUnescape(')
       + section(reg,'static void RegValueSerializeBinary(', 'extern "C" {')
       + section(reg,'LONG WINPORT(RegSetValueEx)(', 'LONG WINPORT(RegQueryInfoKey)('))
part=r'''
#include <cassert>
#include <csignal>
#include <cstring>
#include <sys/file.h>
#include <fstream>
#include <sys/resource.h>
#include <sys/wait.h>
#include <filesystem>
#include <memory>
#include <fcntl.h>
#include <dirent.h>
#include <unistd.h>
#include "sudo.h"
static int ownerCalls, regions;
static bool foreign, allowOwner, readonlyRoot, stopAfterWrite, externalOnly;
static bool separateTemp, failData, competing;
static bool stopBeforeUnlock, stopAfterOwner;
static int registryDevice(const char *p, struct stat *st) {
    int r=stat(p,st);
    if(!r && separateTemp && !strcmp(p,"scratch")) ++st->st_dev;
    return r;
}
static ssize_t controlledWrite(int fd, const void *buf, size_t count){
    if(!failData) return write(fd,buf,count);
    if(competing) {
        std::ofstream("pending")<<"other";
        assert(!rename("pending","REG/key/v-setting"));
    }
    errno=ENOSPC;
    return -1;
}
static int controlledRename(const char *from,const char *to){
    if(separateTemp && !strncmp(to,"scratch/",8)) {errno=EXDEV;return -1;}
    return rename(from,to);
}
static uid_t otherOwner() {return geteuid()==0 ? 1 : 0;}
void sudo_client_region_enter(){++regions;}
void sudo_client_region_leave(){--regions;}
static ino_t sharedInode, assignedInode;
int sdc_fchown(int fd,uid_t owner,gid_t){
    ++ownerCalls;
    assert(regions>0 && owner==otherOwner());
    struct stat item{};
    assert(!fstat(fd,&item) && S_ISREG(item.st_mode) && item.st_ino!=sharedInode);
    if(allowOwner){
        assignedInode=item.st_ino;
        if(stopAfterOwner) _exit(72);
        return 0;
    }
    errno=EPERM;
    return -1;
}
static int registryStat(const char *path,struct stat *st){
    int rc=lstat(path,st);
    if(!rc && foreign && (st->st_ino==sharedInode || st->st_ino==assignedInode)) st->st_uid=otherOwner();
    return rc;
}
static int registryFstat(int fd,struct stat *st){
    int rc=fstat(fd,st);
    if(!rc && foreign && (st->st_ino==sharedInode || st->st_ino==assignedInode)) st->st_uid=otherOwner();
    return rc;
}
static int registryChown(const char *,uid_t,gid_t){errno=EPERM;return -1;}
#define stat(p,s) registryDevice(p,s)
#define write(fd,p,n) controlledWrite(fd,p,n)
#define rename controlledRename
#define fstat registryFstat
#define lstat registryStat
#define lchown registryChown
#define WINPORT_REGISTRY
#include "WinPort/WinPort.h"
#include <sys/stat.h>
#include <WideMB.h>
#if __has_include("utils/src/StagedFile.cpp")
#include "utils/src/StagedFile.cpp"
#endif
#undef lchown
#include "utils/include/cctweaks.h"
#define WINPORT_REG_DIV_VALUE "/v-"
#undef ABORT
#define ABORT() abort()
static std::string registry;
std::string InMyConfig(const char*,bool){return ".";}
std::string InMyTemp(const char*){return "scratch";}
static int checkAccess(const char *path,int mode){
    if ((separateTemp && (registry==path || !strcmp(path,"."))) ||
            (readonlyRoot && registry==path) ||
            (externalOnly && (registry==path || !strcmp(path,".") || !strcmp(path,"scratch")))) {
        errno=EACCES;
        return -1;
    }
    return access(path,mode);
}
#define access checkAccess
static std::string GetRegistrySubroot(const char*) { return registry; }
struct WinPortHandleReg{std::string dir;};
template<class T> struct AutoWinPortHandle {
    T *ptr;
    AutoWinPortHandle(HKEY key):ptr((T*)key){}
    operator bool() const { return ptr != nullptr; }
    T* operator->(){ return ptr; }
};
std::string Wide2MB(LPCWSTR s){return std::string(s,s+wcslen(s));}
void Wide2MB(LPCWSTR s, std::string &out, bool){out=Wide2MB(s);}
void StrWide2MB(const std::wstring &s,std::string& out, bool){out.assign(s.begin(),s.end());}
static int closeKey(int fd){
    if(stopBeforeUnlock) raise(SIGSTOP);
    return close(fd);
}
static int registryFstatAt(int fd,const char *name,struct stat *st,int flags){
    int rc=fstatat(fd,name,st,flags);
    // The interrupted child transferred its staged file to the value owner.
    if(!rc && foreign && !strcmp(name,"item")) st->st_uid=otherOwner();
    return rc;
}
static uid_t registryUid=geteuid();
#define geteuid() registryUid
#define close closeKey
#define fstatat registryFstatAt
''' + lock + r'''
#undef fstatat
#undef close
#undef geteuid
'''
end=r'''
int main(int argc,char **argv){
    registry = argv[1];
    WinPortHandleReg key{registry+"/key"};
    assert(mkdir(key.dir.c_str(),0700)==0);
    auto value=[&](DWORD n) {
        return WINPORT(RegSetValueEx)((HKEY)&key,L"setting",0,REG_DWORD,(const BYTE*)&n,sizeof(n));
    };
    auto file=key.dir+"/v-setting";
    assert(mkdir(file.c_str(),0700)==0);
    auto openError=value(12);
    assert(rmdir(file.c_str())==0);
    assert(value(15)==ERROR_SUCCESS);
    assert(chmod(file.c_str(), 0640)==0);
    auto contents=[&](){
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto wanted=contents();
    assert(wanted=="setting\nDWORD\nf\n");
    struct rlimit saved{};
    assert(getrlimit(RLIMIT_FSIZE,&saved)==0);
    struct rlimit small{4,saved.rlim_max};
    signal(SIGXFSZ,SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE,&small)==0);
    const auto writeError=value(20);
    assert(setrlimit(RLIMIT_FSIZE,&saved)==0);

    assert(openError!=ERROR_SUCCESS && writeError!=ERROR_SUCCESS && contents()==wanted);
#if defined(__APPLE__)
    // Check an access control entry that cannot be represented by mode bits.
    assert(system("chmod +a 'everyone deny execute' key/v-setting") == 0);
#endif
    assert(value(16)==ERROR_SUCCESS && contents()=="setting\nDWORD\n10\n");
#if defined(__APPLE__)
    assert(system("ls -le key/v-setting | grep -q 'everyone deny execute'") == 0);
#endif
    struct stat s{};
    assert(stat(file.c_str(), &s)==0 && (s.st_mode & 0777)==0640);
    const auto linked=key.dir+"/storage";
    assert(rename(file.c_str(),linked.c_str())==0);
    assert(symlink("storage",file.c_str())==0);
    assert(value(17)==ERROR_SUCCESS && contents()=="setting\nDWORD\n11\n");
    assert(lstat(file.c_str(), &s)==0 && S_ISLNK(s.st_mode));
    assert(stat(linked.c_str(), &s)==0 && (s.st_mode & 0777)==0640);
}
'''
check('Registry write and error handling',part+src+end)

lookup = section(reg, 'static std::string LookupIndexedRegItem(', 'void RegEscape(')
delete = section(reg, 'LONG WINPORT(RegDeleteKey)(', 'LONG WINPORT(RegDeleteValue)(')
key_ops = part+r'''
#define WINPORT_REG_DIV_KEY "/k-"
std::string HKDir(HKEY h){return ((WinPortHandleReg*)h)->dir;}
void AppendAndRectifyPath(std::string &,const char*, LPCWSTR){abort();}
int RemoveRegistryFile(const char *p){return unlink(p);}
''' + lookup + delete
check('Shared key deletion reclaims only empty workspaces of other users', key_ops+src+r'''
int main(){
    namespace fs=std::filesystem;
    registry="REG";
    externalOnly=true;
    WinPortHandleReg key{"REG/key"};
    assert(!mkdir("REG",0770) && !mkdir("REG/key",0770));
    DWORD value=42;
    assert(WINPORT(RegSetValueEx)((HKEY)&key,L"setting",0,REG_DWORD,
        (const BYTE*)&value,sizeof(value))==ERROR_SUCCESS);
    const std::string prefix=key.dir+"/.far2l-registry-work-";
    const auto work=prefix+std::to_string(geteuid());
    assert(fs::is_empty(work));
    registryUid=otherOwner();
    auto removeKey=[&](){return WINPORT(RegDeleteKey)((HKEY)&key,nullptr);};
    assert(removeKey()==ERROR_SUCCESS && !fs::exists(key.dir));

    // Never enter another user's workspace or remove lookalikes.
    const auto stage=work+"/.far2l-stage-ABC123";
    const auto mismatch=prefix+std::to_string(geteuid()+2);
    const auto similar=work+"-backup";
    assert(!mkdir("REG/key",0770) && !mkdir(work.c_str(),0700) && !mkdir(stage.c_str(),0700));
    std::ofstream(stage+"/item")<<"pending";
    assert(!mkdir(mismatch.c_str(),0700) && !mkdir(similar.c_str(),0700));
    assert(removeKey()==ERROR_DIR_NOT_EMPTY);
    assert(fs::exists(stage+"/item") && fs::is_directory(mismatch) && fs::is_directory(similar));
}
''')
check('Concurrent registry saves and recovery after interruption', key_ops +
      src.replace('os.close();', 'os.close(); if(stopAfterWrite) { if(separateTemp) raise(SIGSTOP); _exit(70); }') + r'''
int main(){
    assert(!mkdir("scratch",0700));
    enum { NORMAL, FALLBACK, TRANSFERRED };
    for(auto scenario:{NORMAL,FALLBACK,TRANSFERRED}){
        const bool restricted=scenario!=NORMAL;
        separateTemp=readonlyRoot=restricted;
        registry=scenario==TRANSFERRED ? "shared" : (restricted ? "readonly" : "normal");
        assert(!mkdir(registry.c_str(),0700));
        WinPortHandleReg key{registry+"/key"};
        assert(!mkdir(key.dir.c_str(),0700));
        if(restricted) assert(!chmod(registry.c_str(),0555));
        auto save=[&](DWORD n,LPCWSTR name=L"setting"){return WINPORT(RegSetValueEx)((HKEY)&key,name,0,
            REG_DWORD,(const BYTE*)&n,sizeof(n));};
        assert(save(1)==ERROR_SUCCESS);
        int st=0;
        if(scenario==FALLBACK) {
            // A finishing writer must still allow a save to a different value.
            pid_t writer=fork();
            assert(writer>=0);
            if(!writer){stopBeforeUnlock=true;_exit(save(2)==ERROR_SUCCESS ? 0 : 1);}
            assert(waitpid(writer,&st,WUNTRACED)==writer && WIFSTOPPED(st));
            const auto result=save(3,L"other");
            assert(!kill(writer,SIGCONT));
            assert(waitpid(writer,&st,0)==writer && WIFEXITED(st) && WEXITSTATUS(st)==0);
            assert(result==ERROR_SUCCESS && !unlink((key.dir+"/v-other").c_str()));
        }
        foreign=allowOwner=scenario==TRANSFERRED;
        if(foreign) {
            struct stat prior{};
            assert(!chmod((key.dir+"/v-setting").c_str(),0660));
            assert(!stat((key.dir+"/v-setting").c_str(),&prior));
            sharedInode=prior.st_ino;
        }
        pid_t child=fork();
        assert(child>=0);
        if(!child){
            stopAfterOwner=scenario==TRANSFERRED;
            stopAfterWrite=!stopAfterOwner;
            save(2);
            _exit(71);
        }
        if(scenario==FALLBACK) {
            assert(waitpid(child,&st,WUNTRACED)==child && WIFSTOPPED(st));
            const auto result=WINPORT(RegDeleteKey)((HKEY)&key,nullptr);
            assert(kill(child,SIGCONT)==0);
            assert(result==ERROR_ACCESS_DENIED);
            assert(std::filesystem::exists(key.dir+"/v-setting"));
        }
        assert(waitpid(child,&st,0)==child && WIFEXITED(st));
        assert(WEXITSTATUS(st)==(scenario==TRANSFERRED ? 72 : 70));
        if(restricted) {
            assert(!chmod(registry.c_str(),0700));
            assert(!LookupIndexedRegItem(key.dir,WINPORT_REG_DIV_VALUE,0).empty());
            assert(LookupIndexedRegItem(key.dir,WINPORT_REG_DIV_VALUE,1).empty());
        }
        assert(WINPORT(RegDeleteKey)((HKEY)&key,nullptr)==ERROR_SUCCESS);
    }
}
''')
check('Shared registry values request owner preservation before replacement', part+src+r'''
int main(){
    registry="REG";
    assert(!mkdir("REG",0700));
    WinPortHandleReg key{"REG/key"};
    assert(!mkdir(key.dir.c_str(),0700));
    auto save=[&](DWORD n){return WINPORT(RegSetValueEx)((HKEY)&key,L"setting",0,
        REG_DWORD,(const BYTE*)&n,sizeof(n));};
    assert(save(1)==ERROR_SUCCESS);
    assert(chmod("REG/key/v-setting",0660)==0);
    auto contents=[](){
        std::ifstream in("REG/key/v-setting");
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    assert(!ownerCalls);
    struct stat prior{};
    assert(!stat("REG/key/v-setting",&prior));
    sharedInode=prior.st_ino;
    foreign=true;
    assert(save(2)==ERROR_ACCESS_DENIED);
    assert(ownerCalls==1 && !regions && contents()=="setting\nDWORD\n1\n");
    allowOwner=true;
    assert(save(3)==ERROR_SUCCESS);
    assert(ownerCalls==2 && !regions && contents()=="setting\nDWORD\n3\n");
    foreign=false;
    // Simulate unavailable staging roots for a link to another volume.
    externalOnly=true;
    assert(!rename("REG/key/v-setting","REG/key/internal"));
    assert(!symlink("internal","REG/key/v-setting"));
    assert(save(4)==ERROR_SUCCESS && contents()=="setting\nDWORD\n4\n");
    assert(!unlink("REG/key/v-setting"));
    assert(!rename("REG/key/internal","external"));
    assert(!symlink("../../external","REG/key/v-setting"));
    assert(save(5)==ERROR_SUCCESS && contents()=="setting\nDWORD\n5\n");
}
''')

check('Cross-volume cleanup and a linked registry key',part+src+r'''
int main(){
    registry="REG";
    assert(!mkdir("REG",0700) && !mkdir("scratch",0700) && !mkdir("REG/key",0700));
    WinPortHandleReg key{"REG/key"};
    auto save=[&](DWORD n){return WINPORT(RegSetValueEx)((HKEY)&key,L"setting",0,
        REG_DWORD,(const BYTE*)&n,sizeof(n));};
    const char *path="REG/key/v-setting";
    separateTemp=failData=true;
    assert(save(1)==ERROR_WRITE_FAULT && !std::filesystem::exists(path));
    competing=true;
    assert(save(2)==ERROR_WRITE_FAULT);
    std::string other;
    std::ifstream(path)>>other;
    assert(other=="other" && !unlink(path));
    failData=competing=false;
    assert(save(3)==ERROR_SUCCESS);
    assert(save(6)==ERROR_SUCCESS);
    assert(!rename("REG/key","external") && !symlink("../external","REG/key"));
    assert(save(4)==ERROR_SUCCESS);
    std::ifstream in(path);
    std::string v{std::istreambuf_iterator<char>(in),{}};
    assert(v=="setting\nDWORD\n4\n");
}
''')
check('Registry type-only binary query', r'''
#include <cassert>
#include <cstring>
#define WINPORT_REGISTRY
#include "WinPort/WinPort.h"
''' + section('WinPort/src/APIRegistry.cpp','static LONG RegValueDeserializeBinary(', 'static LONG RegValueDeserialize(') +r'''
int main(){
    DWORD size=0;
    BYTE data[2]={};
    assert(RegValueDeserializeBinary("41 02 ",nullptr,&size)==ERROR_SUCCESS && size==2);
    assert(RegValueDeserializeBinary("41 02 ",data,&size)==ERROR_SUCCESS && data[0]==65 && data[1]==2);
    size=1;
    assert(RegValueDeserializeBinary("41 02 ",data,&size)==ERROR_MORE_DATA && size==2);
    assert(RegValueDeserializeBinary("41 02 ",nullptr,nullptr)==ERROR_SUCCESS);
}
''')
