"""Failed writes preserve the previous legacy registry value."""
from native_test import section, check
reg='WinPort/src/APIRegistry.cpp'
src=section(reg,'void RegEscape(', 'void RegUnescape(') +section(reg,'static void RegValueSerializeBinary(', 'extern "C" {')+section(reg,'LONG WINPORT(RegSetValueEx)(', 'LONG WINPORT(RegQueryInfoKey)(')
part=r'''
#include <cassert>
#include <csignal>
#include <cstring>
#include <sstream>
#include <fstream>
#include <sys/resource.h>
#define WINPORT_REGISTRY
#include "WinPort/WinPort.h"
#include <sys/stat.h>
#include <unistd.h>
#include <WideMB.h>
#if __has_include("utils/src/StagedFile.cpp")
#include "utils/src/StagedFile.cpp"
#endif
#include "utils/include/cctweaks.h"
#define WINPORT_REG_DIV_VALUE "/v-"
#undef ABORT
#define ABORT() abort()
static std::string registry;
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
