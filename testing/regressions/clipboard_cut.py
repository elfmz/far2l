"""A failed clipboard write must leave single-line, stream and column selections intact."""
import re
from native_test import ROOT, check, section

single = section('far2l/src/edit.cpp', '\t\tcase KEY_SHIFTNUMDEL:\n\t\tcase KEY_SHIFTDECIMAL:\n\t\tcase KEY_SHIFTDEL:', '\t\tcase KEY_SHIFTINS:')
block = section('far2l/src/editor.cpp', '\t\tcase KEY_CTRLX:', '\t\tcase KEY_CTRLV:')
editor = (ROOT / 'far2l/src/editor.cpp').read_text()
clipboard = (ROOT / 'far2l/src/clipboard.cpp').read_text()
append = ''
if 'Clipboard::PasteForAppend()' in clipboard:
    append = section('far2l/src/clipboard.cpp', 'std::optional<std::wstring> Clipboard::PasteForAppend()', '\n}') + '\n}'
    append = append.replace('Clipboard::', '')
macro = section('far2l/src/macro/macro.cpp', '// Add "S" into Clipboard', 'VMStack.Push(TVar((int64_t)Ret))')
grab = section('far2l/src/console/grabber.cpp', 'FilterGrabbedText(grabbed_text);', 'void Grabber::DisplayObject()')
methods = ''
for start, end in [('Copy', 'Block2Text'), ('VCopy', 'VBlock2Text')]:
    match = re.search(r'(bool|void) Editor::' + start + r'\(int Append\)', editor)
    if match:
        methods += editor[match.start():editor.index('void Editor::' + end, match.start())].replace('Editor::', '')

check('Cut requires clipboard success before deleting the selection', r'''
#include <cassert>
#include <optional>
#include <string>
#include <iostream>
enum {FALSE,TRUE,KEY_SHIFTDEL,KEY_SHIFTNUMDEL,KEY_SHIFTDECIMAL,KEY_CTRLINS,KEY_CTRLNUMPAD0,
      KEY_CTRLX,KEY_CTRLD,FEDITOR_MARKINGBLOCK,FEDITOR_MARKINGVBLOCK,FEDITOR_LOCKMODE,FEDITLINE_PASSWORDMODE};
enum Fault {OK,OPEN,WRITE,CLOSE,READ} fault;
enum { CF_UNICODETEXT };
bool available, emptyText;
std::wstring copied;
int closed=0,errors=0;
struct Clipboard {
    bool Open(){return fault!=OPEN;}
    bool CopyWithHtml(const wchar_t*,const wchar_t*) { std::abort(); }
    bool Copy(const std::wstring &s,bool vertical=false){
        if(fault==WRITE)return false;
        copied=s;assert(vertical==(s==L"column"));return true;
    }
    std::optional<std::wstring> Paste(){
        if (!available || fault == READ) return {};
        return emptyText ? L"" : L"old";
    }
    bool IsFormatAvailable(int) { return available; }
''' + append + r'''
    bool Close(){++closed;return fault!=CLOSE;}
};
#define WINAPI
using BOOL=int;
''' + section('far2l/src/clipboard.cpp','int WINAPI CopyToClipboard(', 'wchar_t *PasteFromClipboardEx(') + r'''
struct Controls {
    struct FlagsType {
        bool locked=false, password=false;
        bool Check(int flag){return (locked && flag==FEDITOR_LOCKMODE) || (password && flag==FEDITLINE_PASSWORDMODE);}
        void Clear(int){}
    } Flags;
    bool erased=false;
    void Show(){}
    void DeleteBlock(){erased=true;}
};
struct Edit: Controls {
    struct Text: std::wstring {
        using std::wstring::wstring;
        const wchar_t* CPtr(){return c_str();}
        int Size(){return int(size());}
    } Str{L"aBCd"};
    int SelStart=1,SelEnd=3;
    int CalcRTrimmedStrSize(){return Str.Size();}
    int RecurseProcessKey(int key){return ProcessKey(key);}
    int ProcessKey(int Key){
        auto my=this;
        const wchar_t* Mask=nullptr;
        switch(Key) {
''' + single + r'''
        }
        return FALSE;
    }
};
struct Editor:Controls {
    Editor *VBlockStart=nullptr;
    void Block2Text(std::wstring& text){text+=L"stream";}
    void VBlock2Text(std::wstring& text){text+=L"column";}
''' + methods + r'''
    int ProcessKey(int Key){
        switch(Key) {
''' + block + r'''
        }
        return FALSE;
    }
};
bool macroAppend() {
    struct {const wchar_t *s(){return L"new";}} Val;
    BOOL Ret;
''' + macro + r'''
        return Ret;
    }
}
void FilterGrabbedText(std::wstring&) {}
void grabAppend() {
    bool append=true;
    std::wstring grabbed_text=L"new", grabbed_html;
''' + grab + r'''
int main(){
    for(auto f:{OPEN,WRITE,CLOSE,OK}){
        fault=f;
        for(int key:{KEY_SHIFTDEL,KEY_SHIFTNUMDEL,KEY_SHIFTDECIMAL}){
            copied.clear();closed=0;
            Edit line;
            line.ProcessKey(key);
            if(line.erased!=(f==OK))++errors;
            assert(line.Str==L"aBCd" && closed==(f==OPEN?0:1));
            if(f==OK)assert(copied==L"BC");
        }
        for(bool vertical:{false,true})for(int key:{KEY_CTRLX,KEY_SHIFTDEL,KEY_SHIFTNUMDEL,KEY_SHIFTDECIMAL}){
            Editor ed;
            ed.VBlockStart=vertical?&ed:nullptr;
            copied.clear();closed=0;
            ed.ProcessKey(key);
            if(ed.erased!=(f==OK))++errors;
            assert(closed==(f==OPEN?0:1));
            if(f==OK)assert(copied==(vertical?L"column":L"stream"));
        }
    }
    fault=OK;
    copied.clear();
    Edit password;
    password.Flags.password=true;
    password.ProcessKey(KEY_CTRLINS);
    assert(!password.erased && copied.empty());
    password.ProcessKey(KEY_SHIFTDEL);
    assert(password.erased && copied.empty());

    Editor append;
    available=true;
    fault=READ;
    closed=0;
    append.Copy(TRUE);
    assert(copied.empty() && closed==1);
    fault=OK;
    append.Copy(TRUE);
    assert(copied==L"oldstream");
    available=false;
    append.Copy(TRUE);
    assert(copied==L"stream");

    available=true;
    fault=READ;
    copied.clear();
    closed=0;
    assert(!macroAppend());
    grabAppend();
    assert(copied.empty() && closed==2);
    fault=OK;
    assert(macroAppend() && copied==L"oldnew");
    grabAppend();
    assert(copied==L"old\nnew");
    emptyText=true;
    append.Copy(TRUE);
    assert(copied==L"stream");
    copied.clear();
    assert(macroAppend() && copied==L"new");
    copied.clear();
    grabAppend();
    assert(copied==L"new");
    emptyText=false;
    available=false;
    copied.clear();
    assert(macroAppend() && copied==L"new");
    copied.clear();
    grabAppend();
    assert(copied==L"new");

    Editor ed;ed.Flags.locked=true;ed.ProcessKey(KEY_CTRLX);assert(!ed.erased);
    ed.Flags.locked=false;fault=OPEN;ed.ProcessKey(KEY_CTRLD);assert(ed.erased);
    std::cerr<<"Wrong deletion decisions: "<<errors<<std::endl;
    assert(!errors);
}
''')
