#include "pulsenet/net/Acceptor.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "pulsenet/base/Log.h"
#include "pulsenet/base/Metrics.h"

namespace pulsenet {

int Acceptor::CreateListenSocket(int port, bool reuse_port, const std::string &ip) {
    Socket sock;
    bool ret = sock.CreateServer(static_cast<uint16_t>(port), ip, true, reuse_port);
    if (!ret) {
        PULSENET_ERR_LOG("ACCEPTOR CREATE SERVER FAILED ON %s:%d", ip.c_str(), port);
        abort();
    }
    return sock.ReleaseFd();
}

Acceptor::Acceptor(EventLoop *loop, int port, bool reuse_port, const std::string &ip)
    : _socket(CreateListenSocket(port, reuse_port, ip)),
      _loop(loop),
      _channel(loop, _socket.Fd()),
      _idle_fd(open("/dev/null", O_RDONLY | O_CLOEXEC)),
      _metrics(nullptr) {
    _channel.SetReadCallback(std::bind(&Acceptor::HandleRead, this));
}

Acceptor::~Acceptor() {
    _channel.Remove();
    if (_idle_fd >= 0) {
        close(_idle_fd);
        _idle_fd = -1;
    }
}

void Acceptor::HandleRead() {
    while (true) {
        int saved_errno = 0;
        int newfd = _socket.Accept(&saved_errno);
        if (newfd < 0) {
            if (saved_errno == EMFILE && _idle_fd >= 0) {
                // fd 耗尽：先关闭占位 fd 腾出名额，接出全连接队列中的连接并立即关闭，避免 LT 死循环
                close(_idle_fd);
                int temp_fd = accept(_socket.Fd(), nullptr, nullptr);
                if (temp_fd >= 0) {
                    close(temp_fd);
                }
                _idle_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
                if (_metrics) _metrics->IncEmfileDrops();
                PULSENET_ERR_LOG("ACCEPTOR EMFILE: DROPPED CONNECTION GRACEFULLY");
            }
            break;
        }
        if (_accept_callback) _accept_callback(newfd);
    }
}

void Acceptor::SetAcceptCallback(const AcceptCallback &cb) { _accept_callback = cb; }

void Acceptor::SetMetrics(Metrics *metrics) { _metrics = metrics; }

void Acceptor::Listen() { _channel.EnableRead(); }

void Acceptor::Stop() {
    _channel.Remove();
    _socket.Close();
}

}  // namespace pulsenet
