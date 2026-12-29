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
#if __has_include("utils/src/StagedFile.cpp")
#include "utils/src/StagedFile.cpp"
#endif
#include "ScopeHelpers.h"
StageIO WinPortStageIO() { return {}; }

FDScope::FDScope(const char *p,int flags,int mode):_fd(open(p,flags,mode)){}
FDScope::~FDScope(){ if (_fd>=0) close(_fd); }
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
