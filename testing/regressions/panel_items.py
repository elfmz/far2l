"""Simulate cancelled enumeration and allocation failure without touching a panel."""
from native_test import check, section

panel = 'plugins/tmppanel/src/TmpClass.cpp'
check('TmpPanel keeps owned entries and releases directory listings on failure', r'''
#include <cassert>
#include <climits>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cstdint>
#include <limits>
enum {FALSE,TRUE,MWarning,MCopyContentsMsg,FMSG_MB_YESNO};
#define ARRAYSIZE(a) (sizeof(a)/sizeof(*a))
struct FAR_FIND_DATA { const wchar_t *lpwszFileName; };
struct PluginPanelItem { FAR_FIND_DATA FindData; int UserData; };
struct {int SelectedCopyContents=1;} Opt;
struct TmpPanel {
    PluginPanelItem *TmpPanelItem;
    int TmpItemsNumber=1;
    int PanelIndex=0;
    int PutDirectoryContents(const wchar_t *);
    void CommitPutFiles(void*,int);
    void RemoveDups(){}
};
using HANDLE=void*;
struct {PluginPanelItem *Items; int ItemsNumber;} CommonPanels[1];
bool StartupOptCommonPanel=true;
int fail, freed, lost, names;
const wchar_t *GetMsg(int){return L"";}
void FreePanelItems(PluginPanelItem *,int){++lost;}
struct {
    int ModuleNumber=0;
    int Message(int,int,const wchar_t*,const wchar_t**,int,int){return 0;}
    bool GetDirList(const wchar_t*,FAR_FIND_DATA **items,int *count) {
        static FAR_FIND_DATA rows[2];
        rows[0].lpwszFileName = L"one";
        rows[1].lpwszFileName = L"two";
        *items=rows; *count=fail==4 ? 0 : 2;
        return fail!=1;
    }
    void FreeDirList(FAR_FIND_DATA *rows,int count) {
        ++freed;
        for (int i=0; i<count; ++i) rows[i].lpwszFileName = nullptr;
    }
    void RestoreScreen(HANDLE){}
} Info;
void *resize(void *p,size_t n){ return fail==2 ? nullptr : realloc(p,n); }
wchar_t *duplicate(const wchar_t *s) {
    if (fail == 3 && !wcscmp(s,L"two")) return nullptr;
    wchar_t *name = wcsdup(s);
    if (name) ++names;
    return name;
}
void releaseName(void *name) {
    assert(name && names>0);
    --names;
    free(name);
}
#define free releaseName
#define realloc resize
#define wcsdup duplicate
''' + section(panel,'int TmpPanel::PutDirectoryContents(', 'int TmpPanel::PutOneFile(') +
    section(panel,'void TmpPanel::CommitPutFiles(', 'int TmpPanel::SetFindList(') + r'''
int main(){
    TmpPanel p;
    p.TmpPanelItem=static_cast<PluginPanelItem*>(calloc(1,sizeof(PluginPanelItem)));
    p.TmpPanelItem->FindData.lpwszFileName=L"original";
    for(int f:{1,2,3,4,0}){
        fail=f;freed=lost=0;
        bool result=p.PutDirectoryContents(L"directory");
        assert(result==(f==0 || f==4));
        p.CommitPutFiles(nullptr,result);
        assert(names == (f == 0 ? 2 : 0));
        assert(!lost && freed==(f==1 ? 0 : 1));
        assert(p.TmpItemsNumber==(f==0 ? 3 : 1));
        assert(CommonPanels[0].Items==p.TmpPanelItem && CommonPanels[0].ItemsNumber==p.TmpItemsNumber);
        assert(!wcscmp(p.TmpPanelItem[0].FindData.lpwszFileName,L"original"));
    }
    for(int i=1;i<3;i++)free((void*)p.TmpPanelItem[i].FindData.lpwszFileName);
#undef free
    assert(names == 0);
    free(p.TmpPanelItem);
}
''')
