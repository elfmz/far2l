from common import check, section

f='far2l/src/dizlist.cpp'
check('Incremental descriptions index, duplicates, continuation and deletion', r'''
#include <cwchar>
#include <cstring>
#include <algorithm>
#include <cassert>
#include <vector>
#include <string>
using FARString=std::wstring;using UINT=unsigned;
int comparisons=0;
int StrCmpNI(const wchar_t*a,const wchar_t*b,size_t n){++comparisons;return wcsncasecmp(a,b,n);}
int StrLength(const wchar_t*s){return wcslen(s);}
bool IsSpace(wchar_t c){return c==L' '||c==L'\t';}
bool IsSpaceOrEos(wchar_t c){return !c||IsSpace(c);}
#define CP_AUTODETECT 0
#include <map>
#include <string_view>
#define private public
#include "far2l/src/dizlist.hpp"
#undef private
int DizList::GetDizPosEx(const wchar_t *s,int *p){return GetDizPos(s,p);}
''' + section(f,'bool DizList::NameLess::operator()', 'void DizList::PR_ReadingMsg') +
section(f,'bool DizList::AddRecord(', 'const wchar_t *DizList::GetDizTextAddr') +
section(f,'int DizList::GetDizPos(', 'static bool DizWriteError(') + r'''
int main(){
    DizList d;
    for(int i=0;i<10000;i++){
        auto name=std::to_wstring(i);
        assert(!d.DeleteDiz(name.c_str()) && d.AddRecord((name+L" text").c_str()));
    }
    assert(comparisons<1500000);
    int pos;assert(d.AddRecord(L"\"a b\" text") && d.AddRecord(L" more"));
    assert(d.GetDizPos(L"A B",&pos)==10000 && pos==5);
    assert(d.DeleteDiz(L"a b") && d.DizData[10001].Deleted && d.GetDizPos(L"a b",nullptr)<0);
    assert(d.AddRecord(L"dup old") && d.AddRecord(L"DUP next"));
    assert(d.DeleteDiz(L"dup") && d.GetDizPos(L"dup",nullptr)==10003);
    assert(d.AddRecord(L"dot. text") && d.GetDizPos(L"dot",nullptr)==10004);
}
''')
