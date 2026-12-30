from native_test import check

check('Key file read errors and snapshot consistency', r'''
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

static int sleeps, reads, errors;
static bool failRead, retry, rewrite, shortRead;
// Model a filesystem reporting subsecond changes even on coarse test volumes.
static int metadataMode;
static void stamp(struct stat *st){
    if (!metadataMode) return;
    if (metadataMode == 4) {
        st->st_mtim = {1700000000, reads * 1000L};
        return;
    }
    st->st_mtim = {1700000000, reads && metadataMode==1 ? 800000000L : 100000000L};
    st->st_ctim = {1700000000, reads && metadataMode==2 ? 800000000L : 100000000L};
    st->st_atim = {1700000000, reads ? 800000000L : 100000000L};
}
int test_fstat(int fd,struct stat *st){
    int rc=::fstat(fd,st);
    if(!rc)stamp(st);
    return rc;
}
int test_stat(const char *path,struct stat *st){
    int rc=::stat(path,st);
    if(!rc)stamp(st);
    return rc;
}
int test_sleep(unsigned){++sleeps;return 0;}
ssize_t test_read(int f,void *b,size_t n){
    ++reads;
    if (shortRead) {
        if (reads == 1) return ::read(f, b, n - 1);
        return 0;
    }
    if(failRead){errno=EIO;return -1;}
    if(rewrite && reads==1){
        const auto count=::read(f,b,n-3);
        assert(count>0);
        std::ofstream("settings.ini")<<"[Display]\nTitle=other\n";
        return count;
    }
    if(retry && reads==1){errno=EINTR;return -1;}
    if(retry && reads==2){
        std::ofstream("next.ini")<<"[Display]\nTitle=fresh\n";
        assert(!rename("next.ini","settings.ini"));
    }
    return ::read(f,b,n);
}
#define usleep test_sleep
#define read test_read
#define fstat(fd,st) test_fstat(fd,st)
#define stat(path,st) test_stat(path,st)
#include "utils/src/KeyFileHelper.cpp"
#undef stat
#undef fstat
#include "utils/src/ScopeHelpers.cpp"
#include "utils/src/StrPrintf.cpp"
#include "utils/src/WideMB.cpp"
#include "utils/src/IntStrConv.cpp"
#include "utils/src/FcntlHelpers.cpp"
#include "utils/src/utils.cpp"
void Panic(const char*, ...) noexcept {std::abort();}
#undef read
#undef usleep
static void expect(bool ok,const char* condition) {
    if(!ok){++errors;std::cerr<<"FAILED "<<condition<<std::endl;}
}
int main(int argc, char **argv){
    assert(!chdir(argv[1]));
    assert(!mkdir(".editorconfig",0700));
    KeyFileReadHelper dir(".editorconfig");
    expect(!dir.IsLoaded() && !reads && !sleeps,"directory is not a settings file");
    std::ofstream("settings.ini")<<"[Display]\nTitle=value\n";
    // A readable prefix followed by an early EOF is not a complete snapshot.
    shortRead = true;
    reads = sleeps = 0;
    KeyFileReadHelper partial("settings.ini");
    assert(!partial.IsLoaded() && !partial.HasSection("Display"));
    assert(reads == 2 && sleeps == 0);
    shortRead = false;
    failRead=true;reads=sleeps=0;
    KeyFileReadHelper bad("settings.ini");
    expect(!bad.IsLoaded() && reads==1 && sleeps==0,"persistent read error is not retried");
    // A caller can set a key without checking IsLoaded(). Neither explicit
    // save nor destruction may replace an existing INI after a read error.
    {
        KeyFileHelper failed("settings.ini");
        assert(!failed.IsLoaded());
        failed.SetString("Other","New","value");
        expect(!failed.Save(),"save refused while read error persists");
        failRead=false;
        std::ofstream("settings.ini") << "[Display]\nTitle=value\nConcurrent=yes\n";
        expect(failed.Save() && failed.IsLoaded(),"explicit save reloads after recovery");
        KeyFileReadHelper recovered("settings.ini");
        expect(recovered.GetString("Display","Concurrent")=="yes","retain settings from another writer");
        expect(recovered.GetString("Other","New")=="value","apply pending key after reload");
    }
    {
        failRead=true;
        KeyFileHelper failed("settings.ini");
        failed.SetString("Display","Title","lost");
        failRead=false;
        // A destructor cannot report or confirm recovery. Leave the file alone.
    }
    expect(KeyFileReadHelper("settings.ini").GetString("Display","Title")=="value",
           "failed load left existing settings intact");
    // History replaces Lines and removes Extras in the same transaction.
    std::ofstream("history.ini") << "[History]\nLines=old\nExtras=stale\n"
        "[Trash]\nName=old\n[Trash/sub]\nName=old\n"
        "[Source]\nKeep=yes\n[Source/sub]\nChild=1\n";
    failRead=true;
    KeyFileHelper history("history.ini");
    assert(!history.IsLoaded());
    history.SetString("History","Lines",L"fresh");
    history.RemoveKey("History","Extras");
    history.RemoveSectionsAt("Trash");
    history.RemoveSection("Trash");
    history.SetString("Trash","New","replacement");
    history.SetString("Source","Before",std::string("value"));
    history.RenameSection("Source","Dest",true);
    history.RemoveKey("Dest","Before");
    history.SetString("Source","After","value");
    assert(!history.Save());
    failRead=false;
    assert(history.Save());
    KeyFileReadHelper saved("history.ini");
    assert(saved.GetString("History","Lines")=="fresh" && !saved.HasKey("History","Extras"));
    assert(!saved.HasSection("Trash/sub") && !saved.HasKey("Trash","Name"));
    assert(saved.GetString("Trash","New")=="replacement");
    assert(saved.GetString("Dest","Keep")=="yes" && saved.GetString("Dest/sub","Child")=="1");
    assert(!saved.HasKey("Dest","Before") && saved.GetString("Source","After")=="value");

    // A removal alone can become dirty only when the old key is reloaded.
    failRead=true;
    KeyFileHelper deletion("history.ini");
    assert(!deletion.IsLoaded());
    deletion.RemoveKey("History","Lines");
    failRead=false;
    assert(deletion.Save(true));
    KeyFileReadHelper afterDelete("history.ini");
    assert(!afterDelete.HasKey("History","Lines"));
    assert(afterDelete.GetString("Dest","Keep")=="yes");

    // Distinguish an unreadable link from a confirmed missing file on retry.
    std::ofstream("retry.ini") << "[Old]\nUnused=old\n";
    failRead=true;
    KeyFileHelper removed("retry.ini");
    assert(!removed.IsLoaded());
    removed.SetString("New","Pending","yes");
    failRead=false;
    assert(unlink("retry.ini")==0 && symlink("absent", "retry.ini")==0);
    assert(!removed.Save() && std::filesystem::is_symlink("retry.ini"));
    assert(unlink("retry.ini")==0 && removed.Save());
    assert(KeyFileReadHelper("retry.ini").GetString("New","Pending")=="yes");

    for (auto path: {"missing.ini", "empty.ini"}) {
        if (!strcmp(path,"empty.ini")) std::ofstream(path).close();
        KeyFileHelper writable(path);
        writable.SetString("Other","New","ok");
        assert(writable.Save());
        assert(KeyFileReadHelper(path).GetString("Other","New")=="ok");
    }
    // Explicit replacement (load=false) is still allowed.
    KeyFileHelper replace("empty.ini",false);
    replace.SetString("Replacement","Key","new");
    assert(replace.Save());
    retry=true;reads=sleeps=0;
    KeyFileHelper w("settings.ini");w.DisableAutoSave();
    retry=false;
    assert(w.GetString("Display","Title")=="fresh" && reads==3);
    // Change the title in place between short reads, keeping size and mtime seconds.
    for (metadataMode=1;metadataMode<=3;++metadataMode){
        std::ofstream("settings.ini")<<"[Display]\nTitle=fresh\n";
        reads=sleeps=0;
        rewrite=metadataMode!=3;
        KeyFileReadHelper snapshot("settings.ini");
        expect(snapshot.GetString("Display","Title")== (rewrite ? "other" : "fresh"),"mixed INI generation");
        expect(sleeps==(rewrite ? 1 : 0),"retry only writes, not access time changes");
    }
    // A continuously changing file cannot keep the caller asleep indefinitely.
    metadataMode = 4;
    rewrite = false;
    reads = sleeps = 0;
    KeyFileReadHelper unstable("settings.ini");
    assert(!unstable.IsLoaded() && reads == 4 && sleeps == 3);
    metadataMode = 0;
    assert(KeyFileReadHelper("settings.ini").IsLoaded());
    assert(!errors);
}
''')
