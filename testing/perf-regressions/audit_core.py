from common import ROOT, section, check

check('Incomplete user menu reads leave the previous commands intact', r'''
#include <cassert>
#include <vector>
#include <string>
using UINT=unsigned;
using LPWSTR=wchar_t*;
constexpr UINT CP_UTF8=65001, CP_WIDE_LE=1200;
struct File{
    int fail;
    bool closed=false;
    bool Close(){closed=true;return fail!=3;}
};
bool GetFileFormat(File& f,UINT&,bool*,bool,bool* error){*error=f.fail==0;return false;}
struct GetFileString{
    File& f;int i=0;
    explicit GetFileString(File& file):f(file){}
    int GetString(LPWSTR* out,UINT,int&){
        static wchar_t title[]=L"A: item", command[]=L"    action";
        if(f.fail==1 && i==1)return -1;
        if(i==2)return 0;
        *out=i++ ? command : title;
        return 1;
    }
    bool HasReadError(){return f.fail==2;}
    bool IsConversionValid(){return f.fail!=4;}
};
void RemoveTrailingSpaces(wchar_t*){}
struct FARString{
    std::string GetMB()const{return "menu";}
};
int s_cfg_reader=0;
struct ConfigReaderScope{static void Update(int&){}};
bool removed=false,imported=false;
struct ConfigWriter{
    ConfigWriter(const std::string&){}
    void RemoveSection(){removed=true;}
};
void ImportMenuLines(const FARString&,std::vector<std::wstring>& lines,size_t&,bool,UINT cp){
    assert(removed && cp==CP_UTF8 && lines.size()==2 && lines.back()==L"    action");
    imported=true;
}
''' + section('far2l/src/usermenu.cpp','static bool ReadMenuLines(', 'static void ImportMenuLines(') +
section('far2l/src/usermenu.cpp','static bool MenuFileToReg(', 'void UserMenu::Present(') + r'''
int main(){
    for(int fail=0;fail<=5;++fail){
        File file{fail};
        assert(MenuFileToReg({},file)==(fail==5));
        assert(file.closed && removed==(fail==5) && imported==(fail==5));
    }
}
''')

def tail(path, start):
    text = (ROOT / path).read_text()
    return text[text.index(start):]

check('Short writes and flush retries preserve byte order', r'''
#include <cassert>
#include <string>
#include <cstdlib>
#include <cstring>
#include <deque>
using DWORD=unsigned;using LPBYTE=unsigned char*;using LPCVOID=const void*;
struct File {
    std::string output;
    std::deque<int> counts;
    bool Write(LPCVOID data,DWORD n,DWORD *actual){
        int count=n;
        if(!counts.empty()){count=counts.front();counts.pop_front();}
        if(count<0)return false;
        output.append((const char*)data,*actual=count);return true;
    }
};
''' + tail('far2l/src/cache.hpp','class CachedWrite') + tail('far2l/src/cache.cpp','CachedWrite::CachedWrite') + r'''
int main(){
    for (int second:{3,-1,0}){
        File f;f.counts={3,second};
        {CachedWrite w(f);assert(w.Write("abcdef",6));assert(w.Flush()==(second==3));
         assert(f.output==(second==3?"abcdef":"abc"));assert(w.Flush());}
        assert(f.output=="abcdef");
    }
    File f;f.counts={3,3};
    std::string big(70000,'z');
    CachedWrite w(f);assert(w.Write(big.data(),big.size()) && f.output==big);
}
''')

check('No-replace rename rejects dangling links and late arrivals', r'''
#include <cassert>
#include <cstdio>
#include <cerrno>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <string>
#ifdef __APPLE__
#define WINPORT_HAVE_RENAMEATX_NP
#elif defined(__linux__)
#define WINPORT_HAVE_RENAMEAT2
#endif
int RenameNoReplaceAt(int,const char*,int,const char*);
''' + section('WinPort/src/NativeFileOperations.cpp','int RenameNoReplace(', '\n#if defined(__APPLE__) || defined(__linux__)') + r'''
using BOOL=bool;using DWORD=unsigned;using LPCWSTR=const char*;
#define WINPORT(n) n
#define sdc_rename rename
#define sdc_lstat lstat
#define sdc_rename_noreplace RenameNoReplace
#define TRUE true
#define FALSE false
int error=0;void SetLastError(int n){error=n;}
enum {ERROR_ALREADY_EXISTS=1,MOVEFILE_REPLACE_EXISTING};
std::string ConsumeWinPath(const char* x){return x;}
bool late=false;
int os_call_int(int (*fn)(const char*,const char*),const char* from,const char* to){
    if(late)assert(!symlink("missing",to));
    return fn(from,to);
}
''' + section('WinPort/src/APIFiles.cpp','BOOL WINPORT(MoveFile)(', 'DWORD WINPORT(GetCurrentDirectory)') + r'''
int main(int argc,char**argv){
    assert(!chdir(argv[1]));close(creat("src",0600));assert(!symlink("missing","dst"));
    for(bool race:{false,true}){
        late=race;if(late)assert(!unlink("dst"));
        assert(!MoveFileEx("src","dst",0) && !access("src",F_OK));
        char buf[12];assert(readlink("dst",buf,sizeof(buf))==7);
#if defined(__APPLE__) || defined(__linux__)
        assert(error==ERROR_ALREADY_EXISTS);
#endif
    }
    late=false;assert(MoveFileEx("src","dst",MOVEFILE_REPLACE_EXISTING));
}
''')

check('Lazy aligned copy storage including allocation failure', r'''
#include <cassert>
#include <cstdint>
#include <memory>
#include <algorithm>
using DWORD=uint32_t;
int allocations=0;
constexpr unsigned COPY_BUFFER_SIZE=0x1000000, COPY_PIECE_MINIMAL=4096;
''' + section('far2l/src/copy.hpp','struct ShellCopyBuffer\n','struct VerifiedMove') +
section('far2l/src/copy.cpp','#define USE_PAGE_SIZE','static const wchar_t *LastParentComponent').replace(
'new (std::nothrow) char[Capacity + USE_PAGE_SIZE]', '++allocations==1 ? nullptr : new char[Capacity + USE_PAGE_SIZE]') + r'''
int main(){
    {ShellCopyBuffer cancelled,rename;assert(!allocations);}
    ShellCopyBuffer b;assert(!b.EnsureAllocated() && !b.Ptr);
    assert(b.EnsureAllocated() && (uintptr_t)b.Ptr%4096==0);
    b.Ptr[b.Capacity-1]=1;assert(b.EnsureAllocated() && allocations==2);
}
''')

check('100k stable panel rows and bounded plugin cursor history', r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <memory>
#include <vector>
#include <list>
#include <optional>
#include <string>
#include <limits>
using FARString=std::wstring;using FILETIME=long;
int created=0,destroyed=0,blocks=0;
struct FileListItem {
    unsigned Position=0;
    FileListItem(){++created;}~FileListItem(){++destroyed;}
};
''' + section('far2l/src/panels/filelist.hpp','template <class T>\nstruct StdVecWrap','struct PluginPanelItemVec') +
section('far2l/src/panels/filelist.hpp','class PluginCursorHistory','struct PluginsListItem') +
section('far2l/src/panels/fldata.cpp','ListDataVec::ListDataVec()', 'FileListItem *ListDataVec::AddParentPoint').replace(
'std::make_unique<Slot[]>(BlockSize)','(++blocks, std::make_unique<Slot[]>(BlockSize))') + r'''
int main(){
    ListDataVec a,b;
    auto first=a.Add();
    for(int i=1;i<100000;i++)assert(a.Add());
    assert(blocks==391 && first==a[0]);
    std::sort(a.begin(),a.end(),[](auto* l,auto* r){return l->Position>r->Position;});
    b.Swap(a);a.Clear();assert(!destroyed && b[99999]==first);
    assert(b.Add()->Position==100000);b.Clear();assert(destroyed==created && created==100001);
    PluginCursorHistory history;
    for(int i=0;i<10000;i++)history.Remember(std::to_wstring(i),L"last");
    assert(!history.Recall(L"9743") && *history.Recall(L"9744")==L"last");
    history.Remember(L"x",L"y");assert(!history.Recall(L"9745") && history.Recall(L"9744"));
    history.Remember(L"x",L"z");assert(*history.Recall(L"x")==L"z");
}
''')

check('Exclusive symlink move fallback preserves link text and checks both names',r'''
#include <cassert>
#include <sys/time.h>
#include "far2l/src/CopyDestination.hpp"
int replace=0;
int timeError=0;
int unlinkFault=0;
bool failReadback=false;
int statFailures=0;
int sdc_lutimes(const char *p,const struct timeval tv[2]){
    if(replace==3)assert(!rename(p,"saved") && !symlink("replacement",p));
    if(timeError){errno=timeError;return -1;}
    return lutimes(p,tv);
}
int sdc_lstat(const char *p,struct stat *s){
    if(statFailures && !strcmp(p,"to")){
        --statFailures;
        errno=EIO;
        return -1;
    }
    return lstat(p,s);
}
ssize_t sdc_readlink(const char *p,char *out,size_t size){
    if(failReadback && !strcmp(p,"to")){
        failReadback=false;
        errno=EIO;
        return -1;
    }
    return readlink(p,out,size);
}
int sdc_unlink(const char *p){
    if(unlinkFault && !strcmp(p,"from")){
        if(unlinkFault==2)assert(!unlink(p)); // Removed, but the reply was lost.
        if(unlinkFault==3)assert(!rename("to","saved") && !symlink("replacement","to"));
        if(unlinkFault==4)assert(!rename(p,"saved") && !symlink("replacement",p));
        errno=EACCES;
        return -1;
    }
    return unlink(p);
}
int sdc_symlink(const char *text,const char *target){
    int result=symlink(text,target);
    if(!result && (replace==1 || replace==2)){
        const char *path=replace==1 ? "from" : target;
        assert(!rename(path,"saved") && !symlink("replacement",path));
    }
    return result;
}
''' + section('far2l/src/copy.cpp','static bool MoveLinkWithoutRename(', '// Without exclusive rename') + r'''
int main(int argc,char **argv){
    assert(!chdir(argv[1]) && !mkdir("folder",0700));
    for(auto text:{"folder","../missing","./folder/../folder"}){
        struct stat original{};
        const timeval times[2]={{1500000000,123000},{1500000010,456000}};
        assert(!symlink(text,"from") && !lutimes("from",times) && !lstat("from",&original));
        assert(!symlink("other","to") && !MoveLinkWithoutRename("from","to",original));
        assert(errno==EEXIST && !unlink("to"));
        assert(MoveLinkWithoutRename("from","to",original));
        struct stat moved{};
        assert(!lstat("to",&moved));
        assert(moved.st_atim.tv_sec==original.st_atim.tv_sec && moved.st_mtim.tv_sec==original.st_mtim.tv_sec);
        assert(moved.st_mtim.tv_nsec/1000==original.st_mtim.tv_nsec/1000);
        char buffer[128]={};
        assert(readlink("to",buffer,sizeof(buffer))==ssize_t(strlen(text)) && !strcmp(text,buffer));
        assert(lstat("from",&original) && errno==ENOENT && !unlink("to"));
    }
    {
        struct stat original{},current{};
        assert(!symlink("folder","from") && !lstat("from",&original));
        failReadback=true;
        assert(!MoveLinkWithoutRename("from","to",original) && errno==EIO && !failReadback);
        assert(!lstat("from",&current) && SameCopyVersion(original,current));
        assert(lstat("to",&current) && errno==ENOENT);
        assert(MoveLinkWithoutRename("from","to",original) && !unlink("to"));
    }
    for(int failures:{1,2}){
        struct stat original{};
        assert(!symlink("../missing","from") && !lstat("from",&original));
        statFailures=failures;
        assert(MoveLinkWithoutRename("from","to",original)==(failures==1));
        assert(!statFailures);
        if(failures==2){
            assert(errno==EIO && !unlink("from")); // No verified identity, keep both names.
        }else assert(lstat("from",&original) && errno==ENOENT);
        char buffer[32]={};
        assert(readlink("to",buffer,sizeof(buffer))==10 && !strcmp(buffer,"../missing"));
        assert(!unlink("to"));
    }
    for(int fault:{1,2,3,4}){
        struct stat original{};
        assert(!symlink("folder","from") && !lstat("from",&original));
        unlinkFault=fault;
        assert(!MoveLinkWithoutRename("from","to",original) && errno==EACCES);
        unlinkFault=0;
        if(fault==1){
            assert(lstat("to",&original) && errno==ENOENT);
            assert(!lstat("from",&original) && MoveLinkWithoutRename("from","to",original));
        }
        char buffer[32]={};
        assert(readlink("to",buffer,sizeof(buffer))>0 && !strcmp(buffer,fault==3 ? "replacement" : "folder"));
        if(fault>=3)assert(!unlink("saved") && !unlink("from"));
        assert(!unlink("to"));
    }
    for(int error:{ENOSYS,ENOTSUP,EIO}){
        struct stat original{};
        assert(!symlink("folder","from") && !lstat("from",&original));
        timeError=error;
        assert(MoveLinkWithoutRename("from","to",original)==(error!=EIO));
        if(error==EIO){
            assert(errno==EIO);
            struct stat check{};
            assert(!lstat("from",&check) && SameCopyVersion(original,check));
            assert(lstat("to",&check) && errno==ENOENT);
            timeError=0;
            assert(MoveLinkWithoutRename("from","to",original));
        }
        assert(!unlink("to"));
    }
    replace=3;timeError=EIO;
    struct stat source{};
    assert(!symlink("folder","from") && !lstat("from",&source));
    assert(!MoveLinkWithoutRename("from","to",source) && errno==EIO);
    char replacement[32]={};
    assert(readlink("to",replacement,sizeof(replacement))==11 && !strcmp(replacement,"replacement"));
    assert(!unlink("from") && !unlink("to") && !unlink("saved"));
    timeError=0;
    for(replace=1;replace<=2;++replace){
        struct stat original{};
        assert(!symlink("folder","from") && !lstat("from",&original));
        assert(!MoveLinkWithoutRename("from","to",original) && errno==ESTALE);
        assert(!unlink("from") && !unlink("to") && !unlink("saved"));
    }
}
''')

check('Unsupported directory rename falls back only outside the source tree',r'''
#include <cassert>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <limits.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#define sdc_stat stat
#define sdc_realpath realpath
enum {FILE_ATTRIBUTE_REPARSE_POINT=1};
struct FAR_FIND_DATA_EX{mode_t dwUnixMode; unsigned dwFileAttributes; uint64_t UnixDevice, UnixNode;};
''' + section('far2l/src/copy.cpp','static bool CanCreateMoveDirectory(', 'std::optional<COPY_CODES> ShellCopy::TryRenameDirectory') + r'''
int main(int argc,char **argv){
    assert(!chdir(argv[1]) && !mkdir("src",0700) && !mkdir("src/child",0700));
    assert(!symlink("src/child","alias"));
    struct stat s{};assert(!stat("src",&s));
    FAR_FIND_DATA_EX src{s.st_mode,0,uint64_t(s.st_dev),uint64_t(s.st_ino)};
    for(int err:{EINVAL,ENOSYS,ENOTSUP}){
        assert(CanCreateMoveDirectory(err,src,"dest"));
        assert(!CanCreateMoveDirectory(err,src,"src/subdir"));
        assert(!CanCreateMoveDirectory(err,src,"alias/subdir"));
    }
    for(int err:{EEXIST,ENOTEMPTY,EPERM,EIO})
        assert(!CanCreateMoveDirectory(err,src,"dest"));
}
''')

sudo = 'WinPort/src/sudo/sudo_client_api.cpp'
check('Exclusive rename uses the same operation on a permission retry',r'''
#include <cassert>
#include <cerrno>
#include <string>
#include <stdexcept>
enum SudoCommand{SUDO_CMD_RENAME_NOREPLACE};
struct ClientReconstructCurDir {explicit ClientReconstructCurDir(const char *&){}};
int localError=EACCES, calls=0;
int RenameNoReplace(const char*,const char*) {errno=localError;return -1;}
bool IsAccessDeniedErrno(){return errno==EACCES||errno==EPERM;}
bool TouchClientConnection(bool modify){return modify;}
struct ClientTransaction{
    explicit ClientTransaction(SudoCommand cmd){assert(cmd==SUDO_CMD_RENAME_NOREPLACE);++calls;}
    int sent=0;
    void SendStr(const char *s){assert(std::string(s)==(sent++?"to":"from"));}
    int RecvInt(){assert(sent==2);return -1;}
    void RecvErrno(){errno=EEXIST;}
};
''' + section(sudo,'static int common_two_paths(', 'extern "C" __attribute__ ((visibility("default"))) int sdc_rename(') +
section(sudo,'extern "C" int sdc_rename_noreplace(', 'extern "C" __attribute__ ((visibility("default"))) int sdc_symlink(') + r'''
int main(){
    assert(sdc_rename_noreplace("from","to")==-1 && errno==EEXIST && calls==1);
    localError=EEXIST;
    assert(sdc_rename_noreplace("from","to")==-1 && errno==EEXIST && calls==1);
}
''')
