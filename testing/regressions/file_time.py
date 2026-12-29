from native_test import check,section

compare = section('far2l/src/panels/filelist.cpp',
                  'if ((Opt.PanelCaseSensitiveCompareSelect && !StrCmp(PtrTempName1, PtrTempName2))',
                  'if (!Cmp && (Item->FileSize').split('{', 1)[1]
check('DOS timestamp bounds and plugin comparison',r'''
#include <cassert>
#include "WinPort/src/APITime.cpp"
void WINPORT(SetLastError)(DWORD){}
''' + section('far2l/src/datetime.cpp','uint64_t FileTimeToUI64(', 'void GetFileDateAndTime(') +r'''
struct Entry { FILETIME WriteTime; };
int compare(Entry *Item,Entry *AnotherItem,bool CompareFatTime=true){
    int Cmp = 0;
''' + compare +r'''
    return Cmp;
}
Entry day(WORD year, WORD sec=0){
    SYSTEMTIME st{};
    st.wYear=year; st.wMonth=st.wDay=1; st.wSecond=sec;
    Entry e{};
    assert(WINPORT(SystemTimeToFileTime)(&st,&e.WriteTime));
    return e;
}
int main(){
    auto first = day(1980), last=day(2107,58), early=day(1970), late=day(2108);
    WORD date=7, time=13;
    for (auto *invalid:{&early,&late}){
        assert(!WINPORT(FileTimeToDosDateTime)(&invalid->WriteTime,&date,&time));
        assert(date==7 && time==13);
    }
    assert(WINPORT(FileTimeToDosDateTime)(&last.WriteTime,&date,&time));
    assert(date==((127<<9)+33) && time==29);
    auto close=day(1980,2);
    assert(compare(&first,&close)==0 && compare(&first,&close,false)<0);
    assert(compare(&early,&first)<0 && compare(&first,&late)<0);
    assert(compare(&late,&last)>0 && compare(&early,&early)==0);

    // Check both the signed-64 transition and the final full millisecond of FILETIME.
    for (WORD y : {1601, 30827, 30829}) {
        auto ft = day(y).WriteTime;
        SYSTEMTIME s{};
        assert(WINPORT(FileTimeToSystemTime)(&ft, &s) && s.wYear == y);
    }
    const FILETIME maximum{0xffffffffu, 0xffffffffu};
    SYSTEMTIME high{};
    assert(WINPORT(FileTimeToSystemTime)(&maximum, &high));
    FILETIME output{};
    assert(WINPORT(SystemTimeToFileTime)(&high, &output));
    assert(output.dwHighDateTime == maximum.dwHighDateTime);
    assert(maximum.dwLowDateTime - output.dwLowDateTime == UINT64_MAX % 10000);
    ++high.wMilliseconds;
    assert(!WINPORT(SystemTimeToFileTime)(&high, &output));
    high.wYear = 65535;
    assert(!WINPORT(SystemTimeToFileTime)(&high, &output));
    assert(output.dwHighDateTime == maximum.dwHighDateTime &&
           maximum.dwLowDateTime - output.dwLowDateTime == UINT64_MAX % 10000);
}
''')
