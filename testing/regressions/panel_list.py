"""Non-destructive panel list publication and single-pass input on a real filesystem."""
from native_test import check, section

panel = 'plugins/tmppanel/src/TmpPanel.cpp'
writer = 'plugins/tmppanel/src/TmpClass.cpp'
check('Panel list streaming, encoding, write failure and publication', r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>
#include <cwchar>
#include <sys/stat.h>
#include <unistd.h>
#include <filesystem>
#include <memory>
#include <fcntl.h>
#include "ScopeHelpers.h"
#include <cstdarg>

static int published, requests, writes, failOn;
static bool noDir, noLink, noExchange, noRename, lostCandidate;
static int directorySyncs, failDirectorySync;
static int syncOutput(int fd) {
    struct stat s{};
    assert(!fstat(fd,&s));
    if(S_ISDIR(s.st_mode) && ++directorySyncs==failDirectorySync){errno=EIO;return -1;}
    return fsync(fd);
}
#define fsync syncOutput
static unsigned mask;
static bool foreignDir;
static int dirStat(int fd,struct stat *st) {
    int rc=fstat(fd,st);
    if(!rc && S_ISDIR(st->st_mode)){
        st->st_mode|=mask;
        if(foreignDir) ++st->st_uid;
    }
    return rc;
}
#if defined(__linux__)
#include <sys/vfs.h>
#elif defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/mount.h>
#endif
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
static int fatStat(int fd, struct statfs *st) {
#ifdef __linux__
    st->f_type=0x4d44;
#else
    strcpy(st->f_fstypename,"msdos");
#endif
    return 0;
}
#define fstatfs(fd,st) fatStat(fd,st)
#endif
#define fstat(fd,st) dirStat(fd,st)
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__) || (defined(__linux__) && defined(SYS_renameat2))
#define HAS_EXCHANGE
static int renameFlags(int from, const char *item, int to, const char *name, int flags){
    if(noRename || (flags==2 && noExchange)){errno=ENOTSUP;return -1;}
    if(lostCandidate && flags==2){
        // A later save arrives before the swap, then the candidate disappears.
        assert(!renameat(to,"pending",to,name));
        assert(!renameat(to,name,from,item));
        return 0;
    }
#ifdef __APPLE__
    return renameatx_np(from,item,to,name,flags);
#else
    return syscall(SYS_renameat2,from,item,to,name,flags);
#endif
}
#ifdef __APPLE__
#define renameatx_np renameFlags
#else
#define syscall(number,...) renameFlags(__VA_ARGS__)
#endif
#endif
static bool denyCreate, moveStage, failOutput, allowRetry, relocateParent;
static std::string directory;
static int createAt(int fd,const char *name,int flags,...) {
    if(noDir && (flags&O_DIRECTORY)){errno=EMFILE;return -1;}
    if (flags&O_CREAT) {
        ++published;
        assert(fd!=AT_FDCWD && (flags&O_EXCL));
        if (denyCreate) {errno=EACCES;return -1;}
    }
    unsigned mode=0;
    if(flags&O_CREAT) {
        va_list args;
        va_start(args,flags);
        mode=va_arg(args,int);
        va_end(args);
    }
    return openat(fd,name,flags,mode);
}
static int makeLink(int from,const char *item,int to,const char *name,int flags){
    if(noLink){errno=ENOTSUP;return -1;}
    return linkat(from,item,to,name,flags);
}
#define linkat makeLink
#define openat createAt
#include "WinPort/src/sudo/PublishList.h"
#undef fsync
#undef fstat
#undef fstatfs
#undef openat
#undef linkat
#undef syscall
#undef renameatx_np
void RandomStringAppend(std::string &name,size_t,size_t,unsigned int){name+="fixture";}
size_t WriteAll(int fd,const void *data,size_t size,size_t){
    if(moveStage) {
        moveStage=false;
        std::filesystem::rename(directory+"/.far2l-stage-fixture",directory+"/moved");
    }
    ++writes;
    if(failOutput || writes==failOn){errno=ENOSPC;return 0;}
    return write(fd,data,size);
}
FDScope::FDScope(const char *p,int flags,int mode):_fd(open(p,flags,mode)){}
void FDScope::CheckedClose(){if(_fd>=0)close(_fd);_fd=-1;}
FDScope::~FDScope(){CheckedClose();}
#define sdc_open open
#define sdc_lstat lstat
#define sdc_realpath realpath
// Exercise the real retry decision and simulate only the sudo transport.
using Sudo::ListSave::Stage;
namespace ListSave = Sudo::ListSave;
enum { SUDO_CMD_PUBLISH_LIST };
bool IsAccessDeniedErrno(){return errno==EACCES || errno==EPERM;}
bool TouchClientConnection(bool modify) {
    assert(modify);
    ++requests;
    return allowRetry;
}
struct ClientTransaction {
    int parent=-1, input=-1, existing=-1;
    std::string name;
    struct stat saved{};
    ClientTransaction(int command){assert(command==SUDO_CMD_PUBLISH_LIST);}
    void SendFD(int fd){(parent==-1 ? parent : input)=fd;}
    void SendStr(const char *text){name=text;}
    void SendInt(int value){existing=value;}
    void SendPOD(const struct stat &s){saved=s;}
    int RecvInt(){
        assert(existing==1 && name=="panel.lst");
        assert(parent!=AT_FDCWD && input>=0);
        denyCreate=false;
        if(relocateParent) {
            std::filesystem::rename(directory,directory+".previous");
            std::filesystem::create_directory(directory);
            std::ofstream(directory+"/panel.lst")<<"new directory";
        }
        return Stage(parent).Write(input,name.c_str(),&saved) ? 0 : errno;
    }
};
''' + section('WinPort/src/sudo/sudo_client_api.cpp', 'extern "C" __attribute__ ((visibility("default"))) int sdc_publish_list(',
              'extern "C" __attribute__ ((visibility("default"))) int sdc_close(') + r'''
struct PluginPanelItem { struct {const wchar_t *lpwszFileName;} FindData; };
enum { NT_MAX_PATH=32768, CP_UTF8, MB_PRECOMPOSED, MB_ERR_INVALID_CHARS };
struct StrBuf {
    std::vector<wchar_t> b;
    explicit StrBuf(int n):b(n){}
    operator wchar_t*(){return b.data();}
    wchar_t* Ptr(){return b.data();}
    int Size(){return int(b.size());}
};
struct {
    void Trim(wchar_t *s) {
        while (*s==L' ') wmemmove(s,s+1,wcslen(s));
        while (*s && s[wcslen(s)-1]==L' ') s[wcslen(s)-1]=0;
    }
    void Unquote(wchar_t *s) {
        if(wcslen(s)>1 && s[0]=='"' && s[wcslen(s)-1]=='"'){
            s[wcslen(s)-1]=0; wmemmove(s,s+1,wcslen(s));
        }
    }
} FSF;
int conversions=0;
int MultiByteToWideChar(int,int,const char *s,int n,wchar_t *out,int cap) {
    ++conversions;
    if(n>cap) return 0;
    for(int i=0;i<n;++i) out[i]=static_cast<unsigned char>(s[i]);
    return n;
}
int PWZ_to_PZ(const wchar_t *s,char *out,int cap) {
    if (*s==L'!') return 0;
    int n=int(wcslen(s))+1;
    assert(cap>=n);
    std::copy_n(s,n,out);
    return n;
}
static bool failWrite, failSync;
static int calls;
static size_t testWrite(int fd, const void *buf,size_t n){
    ++calls;
    if(failWrite) {errno=ENOSPC;return 0;}
    return write(fd,buf,n);
}
static int testSync(int fd){
    if(failSync) {errno=EIO;return -1;}
    return fsync(fd);
}
#define WriteAll testWrite
#define fsync testSync
''' + section(writer,'static bool WriteListFile(', 'void TmpPanel::SaveListFile(') +
    section(panel,'static bool ReadFileLines(', 'static bool ReadFileList(') + r'''
int main(int argc,char **argv){
    const std::string root=std::string(argv[1])+"/data", target=root+"/panel.lst", alias=root+"/alias";
    assert(mkdir(root.c_str(),0700)==0);
    PluginPanelItem entries[]={{{L"one"}},{{L"two"}}};
    auto content=[&](){std::ifstream in(target);return std::string(std::istreambuf_iterator<char>(in),{});};
    failWrite=true;
    assert(!WriteListFile(target,entries,2) && access(target.c_str(),F_OK)!=0);
    std::ofstream(target)<<"old";
    assert(chmod(target.c_str(),0640)==0);
    assert(!WriteListFile(target,entries,2) && content()=="old");
    failWrite=false;failSync=true;
    assert(!WriteListFile(target,entries,2) && content()=="old");
    failSync=false;
    entries[1].FindData.lpwszFileName=L"!bad";
    assert(!WriteListFile(target,entries,2) && content()=="old");
    entries[1].FindData.lpwszFileName=L"two";
    assert(symlink(target.c_str(),alias.c_str())==0);
    calls=0;
    assert(WriteListFile(alias,entries,2) && calls==1);
    struct stat s{};
    assert(lstat(alias.c_str(),&s)==0 && S_ISLNK(s.st_mode));
    assert(stat(target.c_str(),&s)==0 && (s.st_mode&0777)==0640);
    assert(content()=="\xEF\xBB\xBFone\ntwo\n");
    assert(!WriteListFile(root,entries,2));
    assert(published==1 && directorySyncs==2);
    directory=root;
    const auto old=content();
    entries[1].FindData.lpwszFileName=L"update";
    denyCreate=true;
    assert(!WriteListFile(target,entries,2) && content()==old);
    assert(requests==1);
    allowRetry=relocateParent=true;
    assert(WriteListFile(target,entries,2) && requests==2);
    assert(content()=="new directory");
    std::filesystem::remove(target);
    std::filesystem::remove(root);
    std::filesystem::rename(root+".previous",root);
    assert(content().find("update")!=std::string::npos);
    std::ofstream(target)<<old;
    allowRetry=relocateParent=false;
    failOutput=true;
    assert(!WriteListFile(target,entries,2) && content()==old);
    assert(errno==ENOSPC);
    failOutput=false;
    noDir=true;
    assert(!WriteListFile(target,entries,2) && errno==EMFILE);
    noDir=false;
    assert(!std::filesystem::exists(root+"/.far2l-stage-fixture"));
    foreignDir=true;
    assert(!WriteListFile(target,entries,2) && content()==old);
    foreignDir=false;
    assert(!std::filesystem::exists(root+"/.far2l-stage-fixture"));
#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
    for(unsigned extra:{0055,0077}) {
        mask=extra;
        assert(WriteListFile(root+"/fat",entries,2));
        assert(unlink((root+"/fat").c_str())==0);
    }
    mask=0;
#endif
    moveStage=true;
    assert(!WriteListFile(target,entries,2) && !moveStage && content()==old);
    assert(std::filesystem::is_empty(root+"/moved"));
    assert(rmdir((root+"/moved").c_str())==0);
    directorySyncs=0;
    assert(WriteListFile(root+"/new",entries,2) && directorySyncs==2);
    assert(unlink((root+"/new").c_str())==0);
    for(int failure:{1,2}) {
        directorySyncs=0;
        failDirectorySync=failure;
        const int previousRequests=requests;
        assert(!WriteListFile(target,entries,2) && errno==EIO && requests==previousRequests);
        assert(directorySyncs==2 && content().find("update")!=std::string::npos);
        const auto recovery=root+"/.far2l-stage-fixture";
        const auto saved=recovery+(std::filesystem::exists(recovery+"/item")?"/item":"/previous");
        std::ifstream prior(saved);
        assert(std::string(std::istreambuf_iterator<char>(prior),{})==old);
        prior.close();
        assert(!unlink(saved.c_str()) && !rmdir(recovery.c_str()));
        std::ofstream(target)<<old;
    }
    failDirectorySync=0;
    noLink=noRename=true;
    assert(!WriteListFile(target,entries,2) && content()==old);
    writes=0;failOn=2;
    assert(!WriteListFile(root+"/fresh",entries,2) && access((root+"/fresh").c_str(),F_OK)!=0);
    failOn=0;
    assert(WriteListFile(root+"/fresh",entries,2) && unlink((root+"/fresh").c_str())==0);
    noRename=false;
#ifdef HAS_EXCHANGE
    noExchange=true;
    assert(WriteListFile(target,entries,2) && content().find("update")!=std::string::npos);
    noExchange=noLink=false;
    lostCandidate=true;
    std::ofstream(root+"/pending")<<"other";
    assert(!WriteListFile(target,entries,2) && content()=="other");
    lostCandidate=false;
    std::ofstream(target)<<old;
#endif
    noLink=false;
    const std::vector<std::wstring> expected={L"one",L"two"};
    auto readLines=[&]{
        int fd=open(target.c_str(),O_RDONLY);
        assert(fd>=0);
        std::vector<std::wstring> lines;
        assert(ReadFileLines(fd,lines));
        assert(close(fd)==0);
        return lines;
    };
    for(int i=0;i<10;++i) assert(readLines()==expected);
    assert(conversions==20);
    std::ofstream(target)<<"\xEF\xBB\xBF  \"one\"  \r\n\r\n  two ";
    assert(readLines()==expected);
    std::ofstream(target)<<std::string(16385,'s')<<"\n"<<std::string(150000,'a')<<"\rok";
    assert((readLines()==std::vector<std::wstring>{std::wstring(16385,L's'),L"ok"}));
    std::ofstream(target).close();
    assert(readLines().empty());
    std::vector<std::wstring> invalid;
    assert(!ReadFileLines(-1,invalid));
    int channel[2];
    assert(pipe(channel)==0 && close(channel[1])==0);
    assert(!ReadFileLines(channel[0],invalid));
    close(channel[0]);
    for(auto &item:std::filesystem::directory_iterator(root))
        assert(item.path()==alias || item.path()==target);
}
''')
