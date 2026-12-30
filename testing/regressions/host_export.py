"""Offline Move export with empty synthetic host data, real INI files and registry stubs."""
from native_test import ROOT, check

src = ROOT / 'plugins/farftp/src'
ini = (src / 'FTPHost.cpp').read_text()
get = (src / 'HGet.cpp').read_text()
write = ini[ini.index('BOOL FTPHost::WriteINI('):]
helper = get[get.index('static bool ExportHost('):get.index('int FTP::GetHostFiles(')] if 'static bool ExportHost(' in get else ''
transfer = get[get.index('int OverwriteAll ='):]
check('Host export preserves an existing list and source on failed or skipped moves', r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>
#include <filesystem>
#include <unistd.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/acl.h>
#endif
#if __has_include("utils/src/StagedFile.cpp")
#include "utils/src/StagedFile.cpp"
#endif
#include "ScopeHelpers.h"
#include "os_call.hpp"
bool noSpace=false;
int syncs=0;
int controlledSync(int fd){
    ++syncs;
    if(noSpace){errno=ENOSPC;return -1;}
    return fsync(fd);
}
#define fsync controlledSync
#include "utils/src/KeyFileHelper.cpp"
#undef fsync
#include "utils/src/ScopeHelpers.cpp"
#include "utils/src/StrPrintf.cpp"
#include "utils/src/WideMB.cpp"
#include "utils/src/IntStrConv.cpp"
#include "utils/src/FcntlHelpers.cpp"
#include "utils/src/utils.cpp"
void Panic(const char*,...) noexcept {std::abort();}
using BOOL=int;
using LPCSTR=const char*;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
enum {MAX_PATH=1024,PPIF_SELECTED=2,FMSG_WARNING=4,FMSG_DOWN=8,FMSG_ERRORTYPE=16,
      FILE_ATTRIBUTE_DIRECTORY=32};
#define PROC(x)
#define FMSG(x) ""
#define FTPHOST_VERSION "synthetic"
#define IS_SILENT(x) (x)
#define sdc_stat stat
#define StrCpy(d,s,n) snprintf(d,n,"%s",s)
void PasswordToHex(const char*,char *out){*out=0;}
bool DoCreateDirectory(char* path){return !*path || !mkdir(path,0700) || errno==EEXIST;}
struct FTPHost;
struct PluginPanelItem {
    FTPHost* item;
    int Flags=PPIF_SELECTED;
    struct {int dwFileAttributes=0;} FindData;
};
struct FTPHost {
    bool Folder=false;
    char RegKey[64]={};
    const char *Password="",*HostName="",*User="",*HostDescr="",*HostTable="";
    int AskLogin=0,AsciiMode=0,PassiveMode=0,UseFirewall=0,ExtCmdView=0,ExtList=0,ServerType=0;
    int CodeCmd=0,IOBuffSize=0,FFDup=0,UndupFF=0,DecodeCmdLine=0,SendAllo=0,UseStartSpaces=0,ProcessCmd=0;
    static FTPHost *Convert(PluginPanelItem* p){return p->item;}
    void MkINIFile(char* path,const char*,const char* dest){strcpy(path,(std::string(dest)+RegKey).c_str());}
    BOOL WriteINI(LPCSTR);
    void Assign(FTPHost*){}
    bool Write(const char*){return false;}
};
''' + write + r'''
struct RegWipeScope{};
static bool allowDelete=true,cancelled=false,replaceOnPrompt=false;
static int answer=0,prompts=0;
std::vector<std::string> removed;
bool FP_DeleteRegKey(const char* key){removed.emplace_back(key);return allowDelete;}
bool FP_CheckRegKey(const char*){return false;}
int FP_GetRegKey(const char*,const char*,int){return 0;}
bool CheckForEsc(bool){return cancelled;}
void SayMsg(const char*){}
int FMessage(int,void*,const char**,size_t,int buttons){
    if(buttons==5){
        ++prompts;
        if(replaceOnPrompt){
            std::ofstream("out/new")<<"other writer";
            assert(!rename("out/new","out/item.ftp"));
        }
    }
    return answer;
}
struct String:std::string {
    using std::string::string;
    bool Cmp(const char *arg)const{return *this==arg;}
};
void AddEndSlash(String& s,char sep){s+=sep;}
void AddEndSlash(char*,char,size_t){}
struct ListType {
    std::vector<PluginPanelItem> List;
    int Count(){return int(List.size());}
};
''' + helper + r'''
int run(ListType il,bool Move=true,int OpMode=0){
    auto PanelItem=il.List.data();
    int ItemsNumber=il.Count();
    char HostsPath[1024]={};
    String DestPath="out";
    removed.clear();prompts=0;
''' + transfer + r'''
std::string content(std::string p="out/item.ftp"){
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f),{}};
}
int main(int argc,char** argv){
    assert(!chdir(argv[1]) && !mkdir("out",0700));
    FTPHost host{false,"item.ftp"},other{false,"other.ftp"},folder{true,"folder"};
    ListType one{{{&host}}},group{{{&folder},{&host},{&other}}};
    std::ofstream("out/item.ftp")<<"prior";
    noSpace=true;
    auto rc=run(one);
    bool kept=content()=="prior" && removed.empty() && rc==0 && syncs==1;
    fprintf(stderr,"Failed Move: result=%d, original retained=%d, source deletions=%zu, syncs=%d\n",
            rc,content()=="prior",removed.size(),syncs);
    noSpace=false;
    std::ofstream("out/item.ftp")<<"prior";
    std::ofstream("out/other.ftp")<<"second";
    answer=3;
    auto skipped=run(group);
    bool retained=removed.empty() && prompts==1 && content()=="prior" && content("out/other.ftp")=="second";
    fprintf(stderr,"SkipAll: result=%d, source deletions=%zu\n",skipped,removed.size());
    assert(kept && retained && skipped!=1);
    assert(!unlink("out/other.ftp"));
    assert(run(group)==0 && removed==std::vector<std::string>{"other.ftp"});
    assert(content()=="prior" && !content("out/other.ftp").empty());
    answer=2;
    assert(run(group)!=1 && removed.empty() && prompts==2);
    answer=4;
    assert(run(one)==-1 && removed.empty() && content()=="prior");
    answer=0;
    cancelled=true;
    assert(run(one)==-1 && removed.empty() && content()=="prior");
    cancelled=false;
    replaceOnPrompt=true;
    assert(run(one)==0 && removed.empty() && content()=="other writer");
    replaceOnPrompt=false;
    assert(chmod("out/item.ftp",0644)==0);
#ifdef __APPLE__
    assert(std::system("/bin/chmod +a 'everyone allow read' out/item.ftp")==0);
    auto hasEntries=[](){
        errno=0;
        acl_t acl=acl_get_file("out/item.ftp",ACL_TYPE_EXTENDED);
        if(!acl) {assert(errno==ENOENT);return false;}
        acl_entry_t entry;
        bool present=acl_get_entry(acl,ACL_FIRST_ENTRY,&entry)==0;
        acl_free(acl);
        return present;
    };
    assert(hasEntries());
#endif
    assert(run(one,false)==1 && removed.empty());
    struct stat savedHost{};
    assert(stat("out/item.ftp",&savedHost)==0);
    assert((savedHost.st_mode & 0777)==0600 && savedHost.st_uid==geteuid());
#ifdef __APPLE__
    assert(!hasEntries());
#endif
    assert(content().find("Version=synthetic")!=std::string::npos);
    allowDelete=false; assert(run(one)==0 && !content().empty());
    allowDelete=true; assert(run(one)==1 && removed.size()==1 && removed[0]=="item.ftp");
    assert(!unlink("out/item.ftp") && !mkdir("out/item.ftp",0700));
    assert(run(one)==0 && removed.empty() && std::filesystem::is_directory("out/item.ftp"));
    assert(!rmdir("out/item.ftp"));
    noSpace=true;assert(run(one)==0 && removed.empty() && !std::filesystem::exists("out/item.ftp"));
    noSpace=false;
    assert(!symlink("other.ftp","out/item.ftp"));
    std::ofstream("out/other.ftp")<<"untouched";
    assert(run(one)==1 && content("out/other.ftp")=="untouched");
    assert(!std::filesystem::is_symlink("out/item.ftp"));
    ListType empty{{{nullptr,PPIF_SELECTED,{FILE_ATTRIBUTE_DIRECTORY}}}};
    assert(run(empty)!=1 && removed.empty());
    for(const auto& item:std::filesystem::directory_iterator("out"))
        assert(item.path().extension()==".ftp");
}
''')
