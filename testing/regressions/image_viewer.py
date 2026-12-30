import os
from native_test import check, section

# Older glibc releases require explicit linkage for thread creation.
os.environ['CXXFLAGS'] = '-pthread ' + os.environ.get('CXXFLAGS', '')


check('ImageViewer changes and dismissal interrupt ongoing Quick View work', r'''
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <optional>
#include <string>
#include <vector>
#include <chrono>
#include <cstring>
#include <cassert>
#include <type_traits>
using DWORD=unsigned;
struct FS {int DispatchInterThreadCalls(){return 0;}}g_fsf;
struct SMALL_RECT{int Left,Top,Right,Bottom;};
void RectReduce(SMALL_RECT&){}
struct Threaded {
    std::thread t;
    void StartThread(){t=std::thread([this]{ThreadProc();});}
    virtual void* ThreadProc()=0;
    bool WaitThread(DWORD tmo){if(!tmo)return false;t.join();return true;}
};
enum class ImageOpResult{OK};
std::atomic<int> calls{0}, cancelled{0};
struct ImageView {
    std::string name;
    template<class Files> ImageView(int, Files &files) : name(files.front().first) {}
    template<class Flag> ImageOpResult Setup(SMALL_RECT& area,Flag* flag) {
        static_assert(std::is_same_v<std::remove_const_t<Flag>, std::atomic<bool>>);
        const int index = calls.load();
        assert(name == (index == 1 ? "b" : "a"));
        assert(area.Right == (index == 3 ? 2 : 1));
        ++calls;
        while (!flag->load()) std::this_thread::yield();
        ++cancelled;
        return ImageOpResult::OK;
    }
};
''' + section('plugins/ImageViewer/src/ImageAtQV.cpp','class ImageAtQV :','///////////') + r'''
int main(){
    SMALL_RECT rc{0,0,1,1};
    {
        ImageAtQV qv("a",rc);
        while (!calls.load()) std::this_thread::yield();
        qv.Update("b",rc);
        while (calls.load()<2) std::this_thread::yield();
        assert(cancelled==1);
        // Reverse navigation while decoding, then resize the same file.
        qv.Update("a",rc);
        while (calls.load()<3) std::this_thread::yield();
        assert(cancelled==2);
        rc.Right=2;
        qv.Update("a",rc);
        while (calls.load()<4) std::this_thread::yield();
        assert(cancelled==3);
    }
    assert(calls==4 && cancelled==4);
}
''')

check('ImageViewer isolates quick-view errors and never polls an unstarted process', r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
enum { M_CMD_FAILED };
static int startupErrors;
struct { const wchar_t *Msg(int msg) {assert(msg==M_CMD_FAILED);return L"failed";} } g_settings;
void ShowError(const std::vector<std::wstring> &lines) {assert(lines.size()==1); ++startupErrors;}
#define FN_PRINTF_ARGS(n)
enum {COMMAND_TIMEOUT_BEFORE_MESSAGE=300, COMMAND_TIMEOUT_CHECK_CANCEL=100};
std::string StrPrintfV(const char*,va_list){return {};}
void PurgeAccumulatedInputEvents(){}
enum class ImageOpResult { OK, FAILED, CANCELLED };
struct ToolExec {
    bool start=true;
    int delay=0, error=0, polls=0, dialogs=0, killed=0;
    std::atomic<bool> changed{false};
    const std::atomic<bool>* _cancel=&changed;
    bool Start(){return start;}
    bool Wait(int=-1){++polls;return delay--<=0;}
    void KillAndWait(){++killed;}
    int ExecError(){++polls;return error;}
    void ErrorDialog(const char*,int){++dialogs;}
    bool ProgressDialog(const std::string&,const std::string&,const char*,const std::string&){++dialogs;return false;}
    ImageOpResult Run(const std::string&,const std::string&,const char*,const char*,...);
    ImageOpResult run(){return Run("sample","64","missing","test");}
};
''' + section('plugins/ImageViewer/src/ToolExec.cpp','ImageOpResult FN_PRINTF_ARGS(5) ToolExec::Run(', 'void *ToolExec::ThreadProc(') + r'''
int main(){
    ToolExec missing; missing.error=ENOENT;
    assert(missing.run() == ImageOpResult::FAILED && !missing.dialogs);
    ToolExec rejected; rejected.start=false;
    assert(rejected.run() == ImageOpResult::FAILED && !rejected.dialogs && !rejected.polls);
    assert(!startupErrors);
    ToolExec foreground; foreground.start=false; foreground._cancel=nullptr;
    assert(foreground.run()==ImageOpResult::FAILED && !foreground.polls);
    assert(!foreground.dialogs && startupErrors==1);
    ToolExec delayed; delayed.delay=1; delayed.error=ENOENT;
    assert(delayed.run() == ImageOpResult::FAILED && delayed.dialogs==0);
    ToolExec cancelled; cancelled.delay=1; cancelled.changed=true;
    assert(cancelled.run() == ImageOpResult::CANCELLED && cancelled.killed==1);
    ToolExec full; full.error=ENOENT; full._cancel=nullptr;
    assert(full.run() == ImageOpResult::FAILED && full.dialogs==1);
    ToolExec ok; assert(ok.run() == ImageOpResult::OK && !ok.dialogs);
}
''')

check('A failed start must not wait on destruction', r'''
#include <cassert>
#include <cstdio>
int waits;
void CheckedCloseFD(int&) {}
struct ExecAsync {
    bool _started = false, canStart = false;
    bool StartThread() {return canStart;}
    bool Start();
    int _kill_fd[2] = {-1, -1};
    void Wait() { ++waits; }
    ~ExecAsync();
};
''' + section('utils/src/ExecAsync.cpp', 'ExecAsync::~ExecAsync()', 'void ExecAsync::AddArgument(') +
      section('utils/src/ExecAsync.cpp', 'bool ExecAsync::Start()', 'void ExecAsync::Kill(') + r'''
int main() {
    { ExecAsync failed; assert(!failed.Start()); }
    assert(waits == 0);
    {
        ExecAsync retry;
        assert(!retry.Start());
        retry.canStart = true;
        assert(retry.Start());
        assert(!retry.Start()); // A duplicate request must not detach the active worker.
    }
    assert(waits == 1);
}
''')

check('Pipe and fork failures preserve errno before a child starts', r'''
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>
#include <sys/types.h>
struct FDPairScope { int fd[2] = {-1,-1}; };
int pipes;
int pipe_cloexec(int*) {
    if (++pipes == 2) { errno = EMFILE; return -1; }
    return 0;
}
void MakeFDNonCloexec(int) {}
pid_t failFork() { errno = EAGAIN; return -1; }
#define fork failFork
struct ExecAsync {
    std::mutex _mtx;
    std::string _program;
    std::vector<std::string> _args{"sample"};
    int _exec_error = 0;
    void *ThreadProc();
};
''' + section('utils/src/ExecAsync.cpp', 'void *ExecAsync::ThreadProc()', 'if (!pid)') + r'''
    std::abort();
}
int main() {
    ExecAsync runner;
    runner.ThreadProc();
    assert(runner._exec_error == EMFILE);
    runner.ThreadProc();
    assert(runner._exec_error == EAGAIN);
}
''')
