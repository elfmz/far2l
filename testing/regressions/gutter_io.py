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
enum { ECSTATE_MODIFIED=1 };
struct EditorInfo { int TotalLines=2, CurState=ECSTATE_MODIFIED; };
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
    r'''
struct EditorState {
    std::string file="a", repo_root=".", temp_path;
    std::wstring baseline_label=L"old";
    std::string marks="edits", hunks="changes";
    bool dirty=true;
};
struct {std::string baseline="custom";} g_settings;
static int disk, applied, reads;
static bool missing, noHead;
void QuoteCmdArgIfNeed(std::string &) {}
bool FileExists(const std::string &) {return true;}
bool GetRelativePath(const std::string &, const std::string &name, std::string &rel) {rel=name;return true;}
bool RunCommand(const std::string &cmd, std::string &out) {
    if(cmd.find(" show ")!=std::string::npos) {
        ++reads;
        if(missing) return false;
        out="base";
    } else out="diff";
    return true;
}
bool RunDiffCommand(const std::string &,const std::string &,std::string &out,std::string &) {
    ++disk; out.clear(); return !noHead;
}
std::wstring StrMB2Wide(const char *) {return L"custom";}
void ApplyMarksToEditor(EditorState &st) {++applied;}
void BuildMarksFromDiff(const std::string &diff, EditorState &st) {st.marks=diff;}
''' + section(path, 'static bool WriteEditorBufferToTemp(', 'static bool ParseHunkHeader(') +
    section(path, 'struct FileWithEditorContent', 'static void ApplyMarksToEditor(') + r'''
void update(EditorState &st, EditorInfo ei) {
''' + section(path, 'std::string out;\n\tstd::string effective_baseline = g_settings.baseline;', 'static bool GetGutterBackground(') + r'''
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
    for(int modified:{0, int(ECSTATE_MODIFIED)}) {
        EditorInfo info;
        info.CurState=modified;
        EditorState st;
        for(int error:{1,2}) {
            fail=error;
            reads=0;
            update(st,info);
            assert(st.dirty && st.marks=="edits" && st.hunks=="changes" && st.baseline_label==L"old");
            assert(!disk && !applied && reads==(modified ? 0 : 1));
            assert(std::filesystem::is_empty(folder));
        }
        fail=0;
        update(st,info);
        assert(!st.dirty && st.marks=="diff" && applied==1 && !disk);
        applied=0;
        if(!st.temp_path.empty()) assert(unlink(st.temp_path.c_str())==0);
    }
    missing=true;
    EditorState untracked;
    update(untracked, EditorInfo{});
    assert(disk==1 && !untracked.dirty && std::filesystem::is_empty(folder));
    // An unborn HEAD has neither a baseline nor a usable fallback diff.
    g_settings.baseline="head";
    noHead=true;
    EditorState unborn;
    update(unborn, EditorInfo{});
    assert(!unborn.dirty && unborn.marks.empty() && disk==2);
    assert(std::filesystem::is_empty(folder));
    // The repository watcher marks the state dirty after the first commit.
    noHead=missing=false;
    unborn.dirty=true;
    update(unborn, EditorInfo{});
    assert(!unborn.dirty && unborn.marks=="diff" && disk==2);
    assert(unlink(unborn.temp_path.c_str())==0);
    fail=0; std::string empty;
    assert(WriteTextToTempFile("",empty) && unlink(empty.c_str())==0);
}
''')
