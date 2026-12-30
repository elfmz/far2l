"""Simulate terminal reader startup failures without starting a shell."""
import os
from native_test import ROOT, check, section

# Older glibc releases require explicit linkage for thread creation.
os.environ['CXXFLAGS'] = '-pthread ' + os.environ.get('CXXFLAGS', '')

readers = (ROOT / 'far2l/src/vt/vtshell_ioreaders.cpp').read_text()
readers = readers[readers.index('WithThread::WithThread()'):]
start = section('far2l/src/vt/vtshell.cpp', '\tvoid StartIOReaders()', '\tbool ExecuteCommandBegin(')
check('Terminal startup reports pipe/thread failures and recovers',r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <condition_variable>
#include <thread>
#include <os_call.hpp>
#include "WinPort/WinCompat.h"
#include "far2l/src/vt/vtshell_ioreaders.h"
#undef WINPORT
#define WINPORT(name) name
#define ASSERT assert
static bool CloseFAR=false;
static bool fail_pipe=false;
static int starts=0,fail_at=0,wakes=0;
static std::mutex m;
static std::condition_variable cv;
static bool kicked=false;
struct InterThreadLock{std::unique_lock<std::mutex> l{m};};
struct InterThreadLockAndWake:InterThreadLock{
    ~InterThreadLockAndWake(){++wakes;cv.notify_all();}
};
bool WriteConsoleInput(HANDLE,INPUT_RECORD*,int,DWORD*){
    std::lock_guard<std::mutex> lock(m);kicked=true;cv.notify_all();return true;
}
bool ReadConsoleInput(HANDLE,INPUT_RECORD*,int,DWORD*){
    std::unique_lock<std::mutex> lock(m);cv.wait(lock,[]{return kicked;});kicked=false;return true;
}
int pipe_cloexec(int* fds){
    if(fail_pipe){errno=EMFILE;return -1;}
    return pipe(fds);
}
void CheckedCloseFDPair(int* fds){
    for(int i:{0,1})if(fds[i]>=0){assert(!close(fds[i]));fds[i]=-1;}
}
int spawn(pthread_t* t,const pthread_attr_t* a,void*(*f)(void*),void* data){
    if(++starts==fail_at)return EAGAIN;
    return pthread_create(t,a,f,data);
}
#define pthread_create spawn
''' + readers + r'''
#undef pthread_create
struct Shell {
    int _fd_out;
    int _leader_pid = -1;
    unsigned _exit_code = 0;
    bool _console_switch_requested = false;
    int kills = 0;
    void SendSignalToVT(int sig){ assert(sig == SIGKILL); ++kills; }
    void CheckLeaderAlive(bool wait){ assert(wait); _leader_pid = -1; }
    HANDLE _console_handle=nullptr;
    VTInputReader _input_reader{nullptr};
    VTOutputReader _output_reader{nullptr};
    std::mutex _inout_control_mutex;
''' + start + r'''
};
// Do not establish a happens-before edge that could hide a racy stop flag from TSan.
struct Processor: VTOutputReader::IProcessor {
    std::atomic<bool> entered{false}, joining{false};
    bool OnProcessOutput(const char*,int) override {
        entered.store(true,std::memory_order_relaxed);
        while(!joining.load(std::memory_order_relaxed))std::this_thread::yield();
        return true;
    }
};
struct PausedReader: VTOutputReader {
    Processor& handler;
    explicit PausedReader(Processor& p): VTOutputReader(&p), handler(p){}
    void OnJoin() override {
        handler.joining.store(true,std::memory_order_relaxed);
        VTOutputReader::OnJoin();
    }
};
void stopDuringOutput(){
    int fds[2];assert(!pipe(fds));Processor p;
    PausedReader reader(p);reader.Start(fds[0]);
    assert(write(fds[1],"x",1)==1);
    while(!p.entered.load(std::memory_order_relaxed))std::this_thread::yield();
    reader.Stop();close(fds[0]);close(fds[1]);
}
int main(){
    stopDuringOutput();
    int fds[2];assert(!pipe(fds));int errors=0;
    Shell s;s._fd_out=fds[0];
    for(int mode:{0,1,2}){
        fail_pipe=mode==0;
        fail_at=mode;
        starts=wakes=0;
        s._leader_pid=42;
        s._exit_code=0;
        s._console_switch_requested=true;
        s.StartIOReaders();
        {
            InterThreadLock lock;
            if(!s._output_reader.IsDeactivated() || !wakes)++errors;
        }
        s.StopIOReaders();
        if (s._exit_code!=unsigned(-1) || s._leader_pid!=-1 ||
                s._console_switch_requested || s.kills!=mode+1) ++errors;
    }
    fail_at=0;
    s._leader_pid=43;
    s.StartIOReaders();
    {InterThreadLock lock;assert(!s._output_reader.IsDeactivated());}
    close(fds[1]);
    {
        std::unique_lock<std::mutex> lock(m);
        assert(cv.wait_for(lock,std::chrono::seconds(3),[&]{return s._output_reader.IsDeactivated();}));
    }
    s.StopIOReaders();close(fds[0]);
    assert(s._leader_pid==43 && s.kills==3);
    fprintf(stderr,"Unreported reader failures: %d\n",errors);
    assert(!errors);
}
''')

check('Release terminal descriptors after shell retirement', r'''
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

void CheckedCloseFD(int &fd) {
    if (fd >= 0) {
        assert(close(fd) == 0);
        fd = -1;
    }
}

struct VTShell {
    int _fd_in, _fd_out;
    int _pipes_fallback_in = -1, _pipes_fallback_out = -1;
    bool stopped = false;
    VTShell(int in, int out) : _fd_in(in), _fd_out(out) {}
    void StopIOReaders() { stopped = true; }
    void Shutdown() {
        assert(stopped);
        const int devnull = open("/dev/null", O_RDWR);
        assert(devnull != -1);
        assert(dup2(devnull, _fd_in) == _fd_in);
        assert(dup2(devnull, _fd_out) == _fd_out);
        close(devnull);
    }
''' + section('far2l/src/vt/vtshell.cpp', 'virtual ~VTShell()', 'if (_output_disabled_console_handle)') + r'''
    }
};
int main() {
    int fds[2];
    assert(pipe(fds) == 0);
    { VTShell shell(fds[0], fds[1]); }
    for (int fd : fds)
        assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
}
''')
