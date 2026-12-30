"""A failed descriptor send must not wait for a reply from the sudo helper."""
from native_test import check, section

base = 'WinPort/src/sudo/'
check('Send failure closes the connection before waiting for a reply', r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
enum SudoCommand { OP = 1 };
static int sent, received, failAt;
struct LocalSocket {
    void SendFD(int) {
        if(++sent==failAt) throw std::runtime_error("send failed");
    }
    int RecvFD(){std::abort();}
    size_t Send(const void*,size_t len){return len;}
    size_t Recv(void *out,size_t len) {
        ++received;
        SudoCommand reply=OP;
        assert(len==sizeof(reply));
        memcpy(out,&reply,len);
        return len;
    }
};
struct ErrnoSaver {};
std::mutex s_uds_mutex;
std::unique_ptr<LocalSocket> s_uds;
void CloseClientConnection(){s_uds.reset();}
''' + section(base+'sudo_private.h','class BaseTransaction','bool TouchClientConnection(') +
    section(base+'sudo_common.cpp','BaseTransaction::BaseTransaction(', '/////////////////////\n\n#if') +
    section(base+'sudo_client.cpp','ClientTransaction::ClientTransaction(', '\n}') + r'''
int main(){
    for (int fault : {1,2,0}) {
        sent=received=0;
        failAt=fault;
        s_uds.reset(new LocalSocket);
        try {
            ClientTransaction tx(OP);
            tx.SendFD(1);
            tx.SendFD(2);
            assert(!fault);
        } catch(const std::runtime_error &) {
            assert(fault);
        }
        assert(received==(fault ? 0 : 1));
        assert(bool(s_uds)==!fault);
        assert(s_uds_mutex.try_lock());
        s_uds_mutex.unlock();
    }
}
''')
