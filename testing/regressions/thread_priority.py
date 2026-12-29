"""Simulate POSIX scheduler results without changing the caller's priority."""
from native_test import check

check('POSIX scheduler errors and bounds', r'''
#include <cassert>
#include <cerrno>
#include <pthread.h>
#include <sched.h>

static int getError, setError, calls, applied;
static int minimum = 2, maximum = 10;

static int query(pthread_t, int *policy, struct sched_param *p)
{
    *policy = SCHED_OTHER;
    *p = {};
    return getError;
}

static int update(pthread_t, int policy, const struct sched_param *p)
{
    assert(policy == SCHED_OTHER);
    ++calls;
    applied = p->sched_priority;
    return setError;
}

#define pthread_getschedparam query
#define pthread_setschedparam update
#define sched_get_priority_min(policy) (minimum)
#define sched_get_priority_max(policy) (maximum)
#include "WinPort/src/APIThread.cpp"

int main()
{
    errno = EIO;
    getError = EINVAL;
    assert(!WINPORT(SetThreadPriority)(THREAD_PRIORITY_IDLE) && !calls);
    assert(errno == EINVAL);
    getError = 0;
    minimum = -1;
    assert(!WINPORT(SetThreadPriority)(0) && !calls);
    minimum = 2;
    maximum = -1;
    assert(!WINPORT(SetThreadPriority)(0) && !calls);
    maximum = 10;

    errno = EIO;
    setError = EPERM;
    assert(!WINPORT(SetThreadPriority)(THREAD_PRIORITY_HIGHEST) && calls == 1);
    assert(errno == EPERM);
    setError = 0;
    assert(WINPORT(SetThreadPriority)(THREAD_PRIORITY_IDLE) && applied == 2);
    assert(WINPORT(SetThreadPriority)(THREAD_PRIORITY_HIGHEST) && applied == 10);
    assert(WINPORT(SetThreadPriority)(0) && applied == 6);
    assert(calls == 4);
}
''')
