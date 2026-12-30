"""INI publication failure paths and position cache lifetime on disposable files."""
from native_test import ROOT, check

cache = (ROOT / 'far2l/src/hist/poscache.cpp').read_text()
# Use literal keys for the profile-independent tests instead of canonicalizing viewer paths.
cache = (cache[cache.index('FilePositionCache::FilePositionCache'):cache.index('static void MakeSectionName')]
         + 'static void MakeSectionName(const wchar_t* name,std::string& section){section=Wide2MB(name);}\n'
         + cache[cache.index('static size_t ParamCountToSave'):])
check('Viewer and editor position cache', r'''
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

static int errors;
static bool failOnce;
static int syncFile(int fd) {
    if (failOnce) {
        failOnce = false;
        errno = EIO;
        return -1;
    }
    return fsync(fd);
}
#define fsync syncFile
#include "utils/src/KeyFileHelper.cpp"
#undef fsync
#include "utils/src/ScopeHelpers.cpp"
#include "utils/src/StrPrintf.cpp"
#include "utils/src/WideMB.cpp"
#include "utils/src/IntStrConv.cpp"
#include "utils/src/FcntlHelpers.cpp"
#include "utils/src/utils.cpp"
void Panic(const char*, ...) noexcept {std::abort();}
#include "far2l/src/hist/poscache.hpp"
struct Settings {int MaxPositionCache=2048; struct {bool SavePos=true;} EdOpt,ViOpt;} Opt;
void ConfigOptAssertLoaded(){}
std::string InMyConfig(const char*,bool){return "pos.ini";}
''' + cache + r'''
static void expect(bool ok,const char* condition) {
    if(!ok){++errors;std::cerr<<"FAILED "<<condition<<std::endl;}
}
void checkPositions(FilePositionCacheKind kind){
    auto &enabled=kind==FPCK_VIEWER?Opt.ViOpt.SavePos:Opt.EdOpt.SavePos;
    std::ofstream("pos.ini")<<"[old]\nPar=00\n";
    enabled=false;
    {
        FilePositionCache a(kind);
        a.ResetPosition(L"old");
        PosCache p{};
        assert(!a.GetPosition(L"old",p));
        p.Param[0] = 123;
        a.AddPosition(L"session", p);
        PosCache restored{};
        assert(a.GetPosition(L"session", restored) && restored.Param[0] == 123);
        assert(!KeyFileReadHelper("pos.ini").HasSection("session"));
        KeyFileHelper b("pos.ini");
        b.SetString("other","Par","ABCDEF");assert(b.Save());
        assert(KeyFileReadHelper("pos.ini").GetString("other","Par")=="ABCDEF");
    }
    expect(KeyFileReadHelper("pos.ini").GetString("other","Par")=="ABCDEF","disabled cache must not overwrite newer file on exit");
    assert(!KeyFileReadHelper("pos.ini").HasSection("session"));
    enabled=true;
    {
        FilePositionCache retry(kind);
        retry.ResetPosition(L"other");
        failOnce=true;
    }
    expect(!failOnce && !KeyFileReadHelper("pos.ini").HasSection("other"),
           "enabled cache retries one failed save at shutdown");
    for(int count:{0,1,3,-20,INT_MAX}){
        Opt.MaxPositionCache=count;
        {
            KeyFileHelper ini("pos.ini",false);
            for(int i=1;i<=21;++i)ini.SetULL(std::to_string(i),"TS",i);
            assert(ini.Save());
        }
        PosCache p{};p.Param[0]=10;
        FilePositionCache c(kind);
        c.AddPosition(L"new",p);
        KeyFileReadHelper result("pos.ini");
        // The limit is applied before the current position is appended.
        const size_t retained = count >= 0 && count <= 3 ? size_t(count) : 21u;
        expect(result.SectionsCount() == retained + 1, "bounded eviction and invalid limits");
        assert(result.HasSection("new"));
        for (size_t i=1; i<=21; ++i)
            assert(result.HasSection(std::to_string(i)) == (i > 21 - retained));
    }
    Opt.MaxPositionCache=2048;
}
int main(int argc,char**argv){
    assert(!chdir(argv[1]));
    checkPositions(FPCK_VIEWER);checkPositions(FPCK_EDITOR);
    assert(!errors);
}
''')
