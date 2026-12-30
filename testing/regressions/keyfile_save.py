from native_test import check

check('Key file temporary name collisions and close failures', r'''
#include <algorithm>
#include <cassert>
#include <climits>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <unistd.h>
#include <fcntl.h>
#include "KeyFileHelper.h"
#include "ScopeHelpers.h"
#include "utils.h"
#include "os_call.hpp"

static int errors, closeFailures;
static bool failClose, failPublish, failSync;
int test_sync(int fd) {
    if (failSync) { errno = ENOSPC; return -1; }
    return ::fsync(fd);
}
int test_rename(const char *from, const char *to) {
    if (failPublish) {
        errno = EACCES;
        return -1;
    }
    return ::rename(from, to);
}
int test_close(int fd){
    int r=::close(fd);
    if(!r && failClose){++closeFailures;errno=EIO;return -1;}
    return r;
}
#define rename test_rename
#define close test_close
#define fsync test_sync
#include "utils/src/KeyFileHelper.cpp"
#include "utils/src/ScopeHelpers.cpp"
#include "utils/src/StrPrintf.cpp"
#include "utils/src/WideMB.cpp"
#include "utils/src/IntStrConv.cpp"
#include "utils/src/FcntlHelpers.cpp"
#include "utils/src/utils.cpp"
void Panic(const char*, ...) noexcept {std::abort();}
#undef fsync
#undef close
#undef rename
static void expect(bool ok,const char* condition) {
    if(!ok){++errors;std::cerr<<"FAILED "<<condition<<std::endl;}
}
std::string contents(const std::string& path){
    std::ifstream f(path);return {std::istreambuf_iterator<char>(f),{}};
}
int main(int argc, char **argv){
    assert(!chdir(argv[1]));
    KeyFileHelper w("settings.ini",false);
    w.DisableAutoSave();
    const auto temp="settings.ini."+std::to_string(getpid())+"-";
    std::ofstream(temp+"1")<<"unrelated";
    assert(!mkdir((temp+"2").c_str(),0700));
    w.SetString("Display","Title","changed");
    assert(w.Save());
    expect(contents(temp+"1")=="unrelated","preserve occupied file");
    w.SetString("Display","Title","second");
    assert(w.Save());
    expect(std::filesystem::is_directory(temp+"2"),"preserve occupied directory on open failure");
    assert(w.Save());
    w.SetString("Display","Title","final");
    const auto previous=contents("settings.ini");
    failSync=true;
    const bool synced=w.Save();
    failSync=false;
    expect(!synced && contents("settings.ini")==previous, "retain previous settings after sync failure");
    failPublish=true;
    const bool renamed=w.Save();
    failPublish=false;
    expect(!renamed && contents("settings.ini")==previous, "retain previous settings after rename failure");
    failClose=true;
    const bool saved=w.Save();
    failClose=false;
    expect(!saved && closeFailures==1 && contents("settings.ini")==previous,"respect close errors");
    assert(w.Save() && KeyFileReadHelper("settings.ini").GetString("Display","Title")=="final");
    for(auto& child:std::filesystem::directory_iterator(".")){
        auto n=child.path().filename().string();
        if(n.find(temp)==0)assert(n==temp+"1" || n==temp+"2");
    }
    // Exhaust the collision budget. None of the occupied names belongs to this save.
    const auto first = s_tmp_uniq.load() + 1;
    for (unsigned i=0; i<32; ++i)
        std::ofstream(temp + std::to_string(first+i)) << "occupied";
    w.SetString("Display", "Title", "after collisions");
    assert(!w.Save());
    assert(KeyFileReadHelper("settings.ini").GetString("Display","Title")=="final");
    for (unsigned i=0; i<32; ++i)
        assert(contents(temp + std::to_string(first+i)) == "occupied");
    assert(w.Save(true));
    assert(KeyFileReadHelper("settings.ini").GetString("Display","Title")=="after collisions");
    assert(!errors);
}
''')
