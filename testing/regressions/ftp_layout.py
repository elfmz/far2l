import re
from native_test import ROOT, check, section

# Use the SDK record exactly as Plugin.h includes it. Only the private table can
# add padding. Parser implementations are irrelevant to descriptor lookup.
table = 'plugins/farftp/lib/DirList/Main.cpp'
source = (ROOT / table).read_text()
start = 'struct alignas(void *) ListingEntry' if 'struct alignas(void *) ListingEntry' in source else 'static FTPType ListingTypes'
rows = section(table, start, 'static WORD ParseSystemInfo(')
functions = sorted(set(re.findall(r'\bid(?:Dir)?(?:PR)?Parce\w+', rows)))
check('Legacy parser indices and aligned addresses with a packed record', r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#define WINAPI
#define TRUE 1
#define FALSE 0
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
using WORD=uint16_t;
using DWORD=uint32_t;
using BOOL=int;
using LPCSTR=const char *;
struct FTPServerInfo;
struct FTPFileInfo;
#pragma pack(push,1)
''' + section('plugins/farftp/lib/DirList.h','struct FTPType\n','\n};') + r'''
};
#pragma pack(pop)
static BOOL parse(const FTPServerInfo*,FTPFileInfo*,char*,int){return 1;}
static BOOL pwd(const FTPServerInfo*,LPCSTR,char*,size_t){return 1;}
''' + ''.join('#define '+name+(' pwd' if name.startswith('idDir') else ' parse')+'\n'
              for name in functions) + rows +
    section(table,'WORD WINAPI idPRSTypesCount(', '// -----') + r'''
int main(){
    static_assert(offsetof(FTPType,TypeName)==sizeof(BOOL));
    static_assert(sizeof(FTPType)==sizeof(BOOL)+4*sizeof(void*));
    assert(idPRSTypesCount()==13 && idPRSTypeGet(13)==nullptr);
    for(WORD i=0;i<idPRSTypesCount();++i){
        auto *p=idPRSTypeGet(i);
        assert(p && p==idPRSTypeGet(i) && p->Parser==parse);
        assert(reinterpret_cast<uintptr_t>(&p->TypeName)%alignof(void*)==0);
        assert(reinterpret_cast<uintptr_t>(&p->Parser)%alignof(void*)==0);
    }
    assert(!strcmp(idPRSTypeGet(0)->TypeName,"Unix   "));
    assert(!strcmp(idPRSTypeGet(12)->TypeName,"MVS    ") && idPRSTypeGet(12)->PWDParse==pwd);
}
''')

check('Legacy WinPort error mapping', r'''
#include <cerrno>
#include <WinCompat.h>
int main(){
#ifdef EBADE
    static_assert(ERROR_BAD_NET_RESP == EBADE);
#else
    static_assert(ERROR_BAD_NET_RESP == EPROTO);
#endif
#ifdef EBADRQC
    static_assert(ERROR_BAD_DRIVER_LEVEL == EBADRQC);
#else
    static_assert(ERROR_BAD_DRIVER_LEVEL == EINVAL);
#endif
}
''')
