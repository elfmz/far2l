"""Disconnect the helper before and after the publication acknowledgement."""
from common import check, section

replace = section('WinPort/src/sudo/sudo_client_api.cpp', 'int sdc_replace_hardlink(', '\n#endif')
check('Hardlink replacement preserves a confirmed publication', r"""
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <stdexcept>
#include <sys/stat.h>
struct ClientReconstructCurDir { explicit ClientReconstructCurDir(const char *) {} };
int ReplaceHardLinkNative(const char *, const char *, const struct stat &) { errno = EACCES; return -1; }
bool IsAccessDeniedErrno() { return errno == EACCES; }
bool TouchClientConnection(bool) { return true; }
constexpr int SUDO_CMD_REPLACE_HARDLINK = 1;
int result, disconnect;
struct ClientTransaction {
    explicit ClientTransaction(int) {}
    void SendStr(const char *) {}
    template<class T> void SendPOD(T) {}
    int RecvInt() {
        if (disconnect == 1) throw std::runtime_error("lost result");
        return result;
    }
    void RecvErrno() {
        if (disconnect == 2) throw std::runtime_error("lost errno");
        errno = EPERM;
    }
};
""" + replace + r"""
int main() {
    struct stat approved{};
    auto call = [&] { return sdc_replace_hardlink("source", "target", &approved); };
    assert(call() == 0);
    for (result = -1; result <= 1; result += 2) {
        disconnect = 0;
        assert(call() == result && errno == EPERM);
        disconnect = 1;
        assert(call() == -1 && errno == EIO);
        disconnect = 2;
        assert(call() == result && errno == EIO);
    }
}
""")
