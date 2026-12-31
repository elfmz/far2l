"""Run production index and merge logic against an in-memory description file."""
from common import check, section

f = 'far2l/src/dizlist.cpp'
check('Move description deletion waits for a successful destination save', r'''
#include <cassert>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <cstring>
struct FARString:std::wstring{
    using std::wstring::wstring;
    bool IsEmpty()const{return empty();}
    std::string GetMB() const{return {begin(),end()};}
};
int sdc_stat(const char *p,struct stat *st){
    if(!strcmp(p,"missing"))return -1;
    st->st_ino=!strcmp(p,"dest") ? 2 : 1;
    return 0;
}
bool CmpFullNames(const FARString &a,const FARString &b){return a==b;}
const wchar_t *PointToName(const FARString& s){return s.c_str()+(s.rfind(L'/')+1);}
int StrCmpI(const wchar_t* a,const FARString &b){return wcscasecmp(a,b.c_str());}
struct List{
    bool ok=true,saved=false,deleted=false,flushed=false,renamed=false;
    bool replaced=false;
    bool Flush(const FARString&,const wchar_t* = nullptr,bool=false){flushed=true;return saved=ok;}
    void DeleteDiz(const FARString& name){assert(name==L"file");deleted=true;}
    void FlushDiz(){Flush(L"source");}
    void DizRenameSaved(const FARString& name,const List& destination){
        assert(destination.saved);
        if(name==L"file")renamed=true;
        else {assert(name==L"new");replaced=true;}
    }
};
struct ShellCopy{
    std::vector<FARString> PendingDizDeletes,PendingDizRenames;
    FARString strDestDizPath=L"dest",SourceDir=L"source";
    FARString strRenamedName,strCopiedName;
    const FARString &DizDestination(const FARString&) const;
    List DestDiz,SourceDiz;
    List *SrcPanel=&SourceDiz;
    bool Background=false;
    bool SharedDizDirectory=false;
    bool SameDizDirectory() const;
    void FinishDizMove(const FARString&,const FARString&);
    void FlushDiz();
};
''' + section('far2l/src/copy.cpp','const FARString &ShellCopy::DizDestination(', 'void ShellCopy::Execute(') + r'''
int main(){
    for(bool background:{false,true}){
        ShellCopy op;
        op.Background=background;
        const auto name=background ? L"source/file" : L"file";
        op.SharedDizDirectory=op.SameDizDirectory();
        op.FinishDizMove(name,L"file");
        op.DestDiz.ok=false;
        op.FlushDiz();
        assert(op.DestDiz.flushed && !op.SourceDiz.deleted && !op.SourceDiz.flushed);
        op.DestDiz.ok=true;
        op.FlushDiz();
        assert(op.DestDiz.saved && !op.SourceDiz.deleted && !op.SourceDiz.flushed);
        op.PendingDizDeletes.emplace_back(name);
        op.FlushDiz();
        assert(op.SourceDiz.deleted && op.SourceDiz.flushed && op.PendingDizDeletes.empty());
        ShellCopy rename;
        rename.Background=background;
        rename.strDestDizPath=rename.SourceDir;
        rename.SharedDizDirectory=rename.SameDizDirectory();
        rename.strRenamedName=FARString(L"new");
        assert(rename.DizDestination(name)==L"new");
        rename.FinishDizMove(name,rename.DizDestination(name));
        rename.DestDiz.ok=false;
        rename.FlushDiz();
        assert(!rename.SourceDiz.renamed && !rename.SourceDiz.replaced && !rename.SourceDiz.deleted);
        rename.DestDiz.ok=true;
        rename.FinishDizMove(name,L"new");
        rename.FlushDiz();
        assert(rename.DestDiz.saved && rename.DestDiz.deleted && !rename.SourceDiz.deleted);
        assert(rename.SourceDiz.renamed==!background && !rename.SourceDiz.flushed);
        assert(rename.SourceDiz.replaced==!background);
        for(const auto path:{L"source",L"alias",L"missing"}){
            ShellCopy filtered;
            filtered.strDestDizPath=FARString(path);
            if(filtered.strDestDizPath==L"missing")filtered.SourceDir=filtered.strDestDizPath;
            filtered.strCopiedName=FARString(L"FILE");
            filtered.SharedDizDirectory=filtered.SameDizDirectory();
            filtered.FinishDizMove(name,filtered.DizDestination(name));
            filtered.FlushDiz();
            assert(filtered.DestDiz.saved && !filtered.DestDiz.deleted);
            assert(filtered.SourceDiz.renamed && !filtered.SourceDiz.flushed && !filtered.SourceDiz.deleted);
        }
    }
}
''')

check('Concurrent description commits, duplicate deletions and failed reloads', r'''
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cwchar>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
using FARString=std::wstring;
using UINT=unsigned;
#define CP_AUTODETECT 0
#define private public
#include "far2l/src/dizlist.hpp"
#undef private
int StrCmpNI(const wchar_t *a,const wchar_t *b,size_t n){return wcsncasecmp(a,b,n);}
int StrLength(const wchar_t *s){return wcslen(s);}
bool IsSpace(wchar_t c){return c==L' ' || c==L'\t';}
bool IsSpaceOrEos(wchar_t c){return !c || IsSpace(c);}
bool IsEol(wchar_t c){return c==L'\r' || c==L'\n';}
int DizList::GetDizPosEx(const wchar_t *s,int *p){
    return GetDizPos(wcscmp(s,L"requested") ? s : L"legacy",p);
}
std::mutex dispatch;
thread_local int regions=0;
struct SudoClientRegion {
    SudoClientRegion(){++regions;}
    ~SudoClientRegion(){--regions;}
};
template<class T,class F> T InterThreadCall(F action){std::lock_guard<std::mutex> lock(dispatch);return action();}
using Entries=std::vector<std::wstring>;
Entries disk{L"moved old",L"kept unchanged"};
bool failWrite=false,failRead=false,failSync=false,failPartial=false,untouched=true;
bool DizList::CanRepair() const{return untouched;}
int warnings=0;
bool DizWriteError(const wchar_t*){++warnings;return false;}
struct stat version{};
bool SameCopyVersion(const struct stat &a,const struct stat &b){
    return a.st_dev==b.st_dev && a.st_ino==b.st_ino && a.st_size==b.st_size;
}
int testStat(int,struct stat *s){*s=version;return 0;}
#define fstat testStat
''' + section(f,'static std::mutex DizFailureMutex;', 'bool DizList::Read(') + r'''
#undef fstat
bool DizList::Read(const wchar_t*,const wchar_t*,bool silent){
    if(silent)assert(regions);
    Reset();
    if(!DizCanRead(0))return false;
    for(const auto &s:disk){
        if(!AddRecord(s.c_str()) || failRead)return false;
    }
    Modified=false;
    return true;
}
bool DizList::Write(const wchar_t*,const wchar_t*,bool repair){
    assert(regions);
    if(!Modified)return true;
    if(repair)assert(PartialVersion.st_size==7);
    if(!DizCount)assert(repair);
    if(failWrite)return false;
    if(failPartial){
        if(disk.size()==1)disk[0]=L"partial BOM";
        else disk[1].insert(16384,7,L'x');
        PartialWrite=true;
        PartialVersion.st_size=7;
        version=PartialVersion;
        DizRecordFailure(version);
        return false;
    }
    disk.clear();
    for(int i=0;i<DizCount;i++)if(!DizData[i].Deleted)disk.emplace_back(DizData[i].DizText);
    RewriteVisible=failSync;
    return !failSync;
}
void DizList::GetDizName(FARString& name){name=L"descript.ion";}
void QuoteSpaceOnly(FARString&){}
struct {struct{int StartPos=0;} Diz;} Opt;
namespace fmt {struct LeftAlign{};struct Expand{explicit Expand(int){}};}
struct FormatString:std::wstring{
    FormatString &operator<<(fmt::LeftAlign){return *this;}
    FormatString &operator<<(fmt::Expand){return *this;}
    FormatString &operator<<(const std::wstring &s){*this+=s;return *this;}
    operator const wchar_t*() const{return c_str();}
};
''' + section(f,'bool DizList::NameLess::operator()', 'void DizList::PR_ReadingMsg') +
section(f,'bool DizList::AddRecord(', 'const wchar_t *DizList::GetDizTextAddr') +
section(f,'int DizList::GetDizPos(', 'static bool DizWriteError(') +
section(f,'bool DizList::SameRecord(', 'bool DizList::Write(') +
section(f,'bool DizList::AddDizText(', 'bool DizList::CopyDiz(') + r'''
int main(){
    DizList a,b;
    assert(a.Read(L"/same") && b.Read(L"/same"));
    assert(a.AddDizText(L"a",L"first") && b.AddDizText(L"b",L"second") && b.DeleteDiz(L"moved"));
    std::thread t([&]{assert(a.Flush(L"/same"));});assert(b.Flush(L"/same"));t.join();
    std::sort(disk.begin(),disk.end());
    assert((disk==Entries{L"a first",L"b second",L"kept unchanged"}));
    disk={L"dup old",L" old continuation",L"DUP next",L" next continuation"};
    assert(a.Read(L"/same") && a.DeleteDiz(L"dup"));
    const auto original=disk;
    failRead=true;assert(!a.Flush(L"/same") && warnings==1 && a.Modified && disk==original);
    failRead=false;failWrite=true;assert(!a.Flush(L"/same") && a.Modified && disk==original);
    failWrite=false;assert(a.Flush(L"/same"));
    assert((disk==Entries{L"DUP next",L" next continuation"}));
    disk=original;
    assert(a.Read(L"/same") && b.Read(L"/same"));
    assert(a.DeleteDiz(L"dup") && b.DeleteDiz(L"dup"));
    failWrite=true;assert(!a.Flush(L"/same") && !b.Flush(L"/same"));failWrite=false;
    assert(a.AddDizText(L"left",L"edit") && b.AddDizText(L"right",L"edit"));
    assert(a.Flush(L"/same") && b.Flush(L"/same") && !regions);
    assert((disk==Entries{L"DUP next",L" next continuation",L"left edit",L"right edit"}));
    disk=original;
    assert(a.Read(L"/same") && a.DeleteDiz(L"dup"));
    disk[1]=L" changed continuation";
    assert(!a.Flush(L"/same") && disk.size()==4 && disk[1]==L" changed continuation");
    disk=original;
    assert(a.Read(L"/same") && a.DeleteDiz(L"dup"));
    failSync=true;
    assert(!a.Flush(L"/same") && a.Modified);
    assert((disk==Entries{L"DUP next",L" next continuation"}));
    failSync=false;
    disk.push_back(L"unrelated edit");
    assert(a.AddDizText(L"other",L"added") && a.Flush(L"/same"));
    assert((disk==Entries{L"DUP next",L" next continuation",L"unrelated edit",L"other added"}));
    disk=original;
    assert(a.Read(L"/same") && a.AddDizText(L"dup",L"replacement") && a.AddRecord(L" tail"));
    assert(a.Flush(L"/same"));
    assert((disk==Entries{L"DUP next",L" next continuation",L"dup replacement",L" tail"}));
    disk=original;
    assert(a.Read(L"/same") && a.AddDizText(L"dup",L"replacement "));
    failSync=true;
    assert(!a.Flush(L"/same") && disk.back()==L"dup replacement ");
    failSync=false;
    // Read strips trailing spaces from every line before the retry.
    disk.back().pop_back();
    assert(a.Flush(L"/same"));
    assert((disk==Entries{L"DUP next",L" next continuation",L"dup replacement"}));
    for(bool conflict:{false,true}){
        disk={L"item old"};
        assert(a.Read(L"/same") && a.AddDizText(L"item",L"replacement "));
        assert(a.AddRecord(L" tail\t") && a.AddRecord(L"  "));
        failSync=true;assert(!a.Flush(L"/same"));failSync=false;
        disk={L"item replacement",conflict ? L" changed" : L" tail"};
        assert(a.AddDizText(L"item",L"corrected"));
        if(conflict){
            assert(!a.Flush(L"/same") && a.Modified && errno==ESTALE);
            assert(disk.back()==L" changed");
        }else{
            assert(a.Flush(L"/same") && disk==Entries{L"item corrected"});
        }
    }
    disk={L"old text",L"keep original"};
    assert(a.Read(L"/same") && a.AddDizText(L"old",L"retained") && a.AddDizText(L"keep",L"changed"));
    failWrite=true;assert(!a.Flush(L"/same"));failWrite=false;
    disk={L"OLD duplicate",L"keep original",L"new retained"};
    assert(b.Read(L"/same") && !a.RenameSaved(L"old",b) && a.Flush(L"/same"));
    assert((disk==Entries{L"OLD duplicate",L"new retained",L"keep changed"}));
    for(bool deletion:{false,true}){
        disk={L"old moved",L"new replaced",L"keep original"};
        assert(a.Read(L"/same"));
        assert(deletion ? a.DeleteDiz(L"new") : a.AddDizText(L"new",L"stale"));
        assert(a.DeleteDiz(L"keep"));
        failWrite=true;assert(!a.Flush(L"/same"));failWrite=false;
        assert(b.Read(L"/same") && b.DeleteDiz(L"old") && b.AddDizText(L"new",L"moved"));
        assert(b.Flush(L"/same",nullptr,true));
        assert(!a.RenameSaved(L"old",b) && !a.RenameSaved(L"new",b));
        assert(a.GetDizPos(L"old",nullptr)<0);
        const int row=a.GetDizPos(L"new",nullptr);
        assert(row>=0 && !wcscmp(a.DizData[row].DizText,L"new moved"));
        assert(a.Flush(L"/same") && disk==Entries{L"new moved"});
    }
    disk={L"old moved",L"new. replaced",L"keep original"};
    assert(a.Read(L"/same") && b.Read(L"/same"));
    failWrite=true;
    assert(a.AddDizText(L"new",L"stale1") && !a.Flush(L"/same"));
    assert(a.AddDizText(L"new",L"stale2") && !a.Flush(L"/same"));
    failWrite=false;
    assert(a.AddDizText(L"keep",L"changed"));
    assert(b.DeleteDiz(L"old") && b.AddDizText(L"new",L"moved") && b.Flush(L"/same",nullptr,true));
    assert(!a.RenameSaved(L"old",b) && !a.RenameSaved(L"new",b) && a.Flush(L"/same"));
    assert((disk==Entries{L"new moved",L"keep changed"}));
    disk={L"legacy old",L"c keep"};
    assert(a.Read(L"/same") && a.DeleteDiz(L"requested"));
    failWrite=true;assert(!a.Flush(L"/same"));
    failWrite=false;assert(a.Flush(L"/same") && disk==Entries{L"c keep"});
    const std::wstring large=L"b "+std::wstring(22000,L'y');
    disk={L"a old",large,L"c keep"};
    assert(a.Read(L"/same") && a.AddDizText(L"a",L"replacement"));
    assert(b.Read(L"/same") && b.AddDizText(L"other",L"job"));
    failPartial=true;
    assert(!a.Flush(L"/same") && a.Modified && disk[1]!=large);
    failPartial=false;
    const auto damaged=disk;
    assert(!b.Flush(L"/same") && b.Modified && disk==damaged);
    untouched=false;
    assert(!a.Flush(L"/same") && a.Modified);
    untouched=true;
    assert(a.AddDizText(L"d",L"added") && a.Flush(L"/same"));
    assert((disk==Entries{large,L"c keep",L"a replacement",L"d added"}));
    assert(b.Flush(L"/same"));
    assert((disk==Entries{large,L"c keep",L"a replacement",L"d added",L"other job"}));
    disk={L"last record"};
    assert(a.Read(L"/same") && a.DeleteDiz(L"last"));
    failPartial=true;
    assert(!a.Flush(L"/same") && disk==Entries{L"partial BOM"});
    failPartial=false;
    assert(a.Flush(L"/same") && disk.empty() && !a.Modified);
}
''')

check('Description reader distinguishes EIO after a partial line from EOF', r'''
#include <cassert>
#include <cstring>
#include <cstdint>
#include <cerrno>
#include <vector>
using DWORD=unsigned;
struct File{
    bool fail; int calls=0;
    bool Read(char *out,size_t,DWORD *n){
        if(!calls++){memcpy(out,"one\ntwo",7); *n=7;return true;}
        if(fail){errno=EIO;return false;}
        *n=0;return true;
    }
};
''' + section('far2l/src/filestr.hpp','struct GetFileStringContext','template <class CHAR_T>') +
section('far2l/src/filestr.cpp','#define DELTA','OldGetFileString::OldGetFileString') +
section('far2l/src/filestr.cpp','template <class CHAR_T>\nclass TypedStringReader','GetFileString::GetFileString') + r'''
int main(){
    for(bool fail:{false,true}){
        File file{fail};GetFileStringContext context(file);
        TypedStringReader<char> reader(context);char *s=nullptr;int length=0;
        assert(reader.GetString(&s,length)==1 && !context.ReadFailed);
        assert(reader.GetString(&s,length)==(fail?-1:1) && context.ReadFailed==fail);
    }
}
''')
