"""GitGutter must never compare a partial baseline or editor buffer."""
from native_test import check, section

path = 'plugins/gitgutter/src/gitgutter.cpp'
check('GitGutter complete temporary writes and failure cleanup', r'''
#include <cassert>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <string>
#include <unistd.h>
static std::string folder;
static int fail, closes;
static std::string InMyTemp(const char *) { return folder + "/input-XXXXXX"; }
static size_t test_write(const void *p, size_t n, size_t len, FILE *f) {
    return fwrite(p,n,fail==1 && len ? len-1 : len,f);
}
static int test_close(FILE *f) {
    ++closes;
    int rc = fclose(f);
    return fail==2 ? EOF : rc;
}
struct EditorInfo { int TotalLines=2; };
struct EditorGetString { int StringNumber=0, StringLength=1; const wchar_t *StringText=L"x", *StringEOL=nullptr; };
static bool GetEditorInfo(EditorInfo &) { return true; }
enum { ECTL_GETSTRING };
struct Editor {
    bool EditorControl(int,EditorGetString *s) { return fail!=3 || !s->StringNumber; }
} g_info;
void Wide2MB(const wchar_t *,int,std::string& out,bool) { out="x"; }
void Wide2MB(const wchar_t *,std::string &out,bool) { out+='\n'; }
#define fwrite test_write
#define fclose test_close
''' + section(path, 'static FILE *MakeTempFile(', 'static bool RunCommand(') +
    section(path, 'static bool WriteEditorBufferToTemp(', 'static bool WriteBaselineToTemp(') + r'''
int main(int argc,char **argv) {
    folder=std::string(argv[1]) + "/output";
    assert(std::filesystem::create_directory(folder));
    for (bool editor : {false,true}) {
        for (int failure=1;failure<=(editor ? 3 : 2);++failure) {
            std::string path;
            auto run=[&]{return editor ? WriteEditorBufferToTemp(path) : WriteTextToTempFile("x\nx",path);};
            fail=0;
            assert(run() && !path.empty());
            std::ifstream input(path);
            assert(std::string(std::istreambuf_iterator<char>(input), {})=="x\nx");
            input.close();
            if (!editor) { assert(unlink(path.c_str())==0); path.clear(); }
            fail=failure;
            closes=0;
            assert(!run() && path.empty() && closes==1);
            assert(std::filesystem::is_empty(folder));
        }
    }
    fail=0; std::string empty;
    assert(WriteTextToTempFile("",empty) && unlink(empty.c_str())==0);
}
''')
