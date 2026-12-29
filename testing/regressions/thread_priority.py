from native_test import check

check('POSIX scheduler errors', r'''
#include <cassert>
#include <cerrno>
#include <cstring>
#include <pthread.h>
#include <vector>
static int getError, setError, calls;
static int query(pthread_t, int *policy, struct sched_param *p) {
    *policy = SCHED_OTHER;
    *p = {};
    return getError;
}
static int update(pthread_t, int, const struct sched_param*) {
    ++calls;
    return setError;
}
#define pthread_getschedparam query
#define pthread_setschedparam update
#include "WinPort/src/APIThread.cpp"

int main(){
    getError = EINVAL;
    assert(!WINPORT(SetThreadPriority)(THREAD_PRIORITY_IDLE) && !calls);
    getError = 0;
    setError = EPERM;
    assert(!WINPORT(SetThreadPriority)(THREAD_PRIORITY_HIGHEST) && calls == 1);
    setError = 0;
    assert(WINPORT(SetThreadPriority)(0) && calls == 2);
}
''')
