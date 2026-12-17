#include "pulsenet/net/Connector.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "pulsenet/base/Log.h"
#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

constexpr uint64_t Connector::kDefaultInitRetryDelayMs;
constexpr uint64_t Connector::kMaxRetryDelayMs;

Connector::Connector(EventLoop *loop, const std::string &ip, uint16_t port)
    : _loop(loop),
      _server_ip(ip),
      _server_port(port),
      _connect(false),
      _state(kDisconnected),
      _init_retry_delay_ms(kDefaultInitRetryDelayMs),
      _retry_delay_ms(kDefaultInitRetryDelayMs),
      _retry_timer_id(0) {}

Connector::~Connector() {
    if (_retry_timer_id != 0) {
        _loop->CancelTimer(_retry_timer_id);
        _retry_timer_id = 0;
    }
    if (_channel) {
        int sockfd = _channel->Fd();
        _channel->Remove();
        _channel.reset();
        if (sockfd >= 0) {
            close(sockfd);
        }
    }
}

void Connector::SetNewConnectionCallback(const NewConnectionCallback &cb) {
    _new_conn_callback = cb;
}

void Connector::SetInitRetryDelayMs(uint64_t delay_ms) {
    if (delay_ms > 0) {
        _init_retry_delay_ms = delay_ms;
        _retry_delay_ms = delay_ms;
    }
}

void Connector::Start() {
    _connect.store(true, std::memory_order_release);
    std::weak_ptr<Connector> weak_self = shared_from_this();
    _loop->RunInLoop([weak_self]() {
        if (auto self = weak_self.lock()) {
            self->StartInLoop();
        }
    });
}

void Connector::Restart() {
    _loop->AssertInLoop();
    _state = kDisconnected;
    _retry_delay_ms = _init_retry_delay_ms;
    _connect.store(true, std::memory_order_release);
    StartInLoop();
}

void Connector::Stop() {
    _connect.store(false, std::memory_order_release);
    std::weak_ptr<Connector> weak_self = shared_from_this();
    _loop->QueueInLoop([weak_self]() {
        if (auto self = weak_self.lock()) {
            self->StopInLoop();
        }
    });
}

void Connector::StartInLoop() {
    _loop->AssertInLoop();
    if (_connect.load(std::memory_order_acquire) && _state == kDisconnected) {
        Connect();
    }
}

void Connector::StopInLoop() {
    _loop->AssertInLoop();
    if (_retry_timer_id != 0) {
        _loop->CancelTimer(_retry_timer_id);
        _retry_timer_id = 0;
    }
    if (_state == kConnecting) {
        _state = kDisconnected;
        int sockfd = RemoveAndResetChannel();
        if (sockfd >= 0) {
            close(sockfd);
        }
    }
}

void Connector::Connect() {
    int sockfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
    if (sockfd < 0) {
        PULSENET_ERR_LOG("CONNECTOR CREATE SOCKET FAILED: %s", strerror(errno));
        return;
    }

    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(_server_port);
    if (inet_pton(AF_INET, _server_ip.c_str(), &addr.sin_addr) <= 0) {
        PULSENET_ERR_LOG("CONNECTOR INVALID IP: %s", _server_ip.c_str());
        close(sockfd);
        return;
    }

    int ret = connect(sockfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
    int saved_errno = (ret == 0) ? 0 : errno;
    switch (saved_errno) {
        case 0:
        case EINPROGRESS:
        case EINTR:
        case EISCONN:
            Connecting(sockfd);
            break;

        case EAGAIN:
        case EADDRINUSE:
        case EADDRNOTAVAIL:
        case ECONNREFUSED:
        case ENETUNREACH:
            Retry(sockfd);
            break;

        default:
            PULSENET_ERR_LOG("CONNECTOR CONNECT %s:%u FAILED: %s", _server_ip.c_str(), _server_port,
                            strerror(saved_errno));
            close(sockfd);
            break;
    }
}

void Connector::Connecting(int sockfd) {
    _state = kConnecting;
    assert(!_channel);
    _channel.reset(new Channel(_loop, sockfd));
    _channel->SetWriteCallback(std::bind(&Connector::HandleWrite, this));
    _channel->SetErrorCallback(std::bind(&Connector::HandleError, this));
    _channel->EnableWrite();
}

int Connector::RemoveAndResetChannel() {
    if (!_channel) {
        return -1;
    }
    int sockfd = _channel->Fd();
    _channel->DisableAll();
    _channel->Remove();
    // 延迟到当前事件处理完毕后再析构 Channel，避免在 Channel::HandleEvent 内自毁
    Channel *raw_channel = _channel.release();
    _loop->QueueInLoop([raw_channel]() { delete raw_channel; });
    return sockfd;
}

void Connector::HandleWrite() {
    if (_state != kConnecting) {
        return;
    }
    int sockfd = RemoveAndResetChannel();
    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) {
        err = errno;
    }
    if (err != 0) {
        PULSENET_DBG_LOG("CONNECTOR SO_ERROR (%s:%u): %s", _server_ip.c_str(), _server_port,
                        strerror(err));
        Retry(sockfd);
        return;
    }

    _state = kConnected;
    _retry_delay_ms = _init_retry_delay_ms;
    if (_connect.load(std::memory_order_acquire)) {
        if (_new_conn_callback) {
            _new_conn_callback(sockfd);
        } else {
            close(sockfd);
        }
    } else {
        close(sockfd);
    }
}

void Connector::HandleError() {
    if (_state != kConnecting) {
        return;
    }
    int sockfd = RemoveAndResetChannel();
    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) {
        err = errno;
    }
    PULSENET_DBG_LOG("CONNECTOR HANDLE ERROR (%s:%u): %s", _server_ip.c_str(), _server_port,
                    strerror(err));
    Retry(sockfd);
}

void Connector::Retry(int sockfd) {
    if (sockfd >= 0) {
        close(sockfd);
    }
    _state = kDisconnected;
    if (!_connect.load(std::memory_order_acquire)) {
        return;
    }
    PULSENET_DBG_LOG("CONNECTOR RETRY %s:%u IN %lu ms", _server_ip.c_str(), _server_port,
                    static_cast<unsigned long>(_retry_delay_ms));
    std::weak_ptr<Connector> weak_self = shared_from_this();
    _retry_timer_id = _loop->RunAfterMs(_retry_delay_ms, [weak_self]() {
        if (auto self = weak_self.lock()) {
            self->_retry_timer_id = 0;
            self->StartInLoop();
        }
    });
    _retry_delay_ms = std::min(_retry_delay_ms * 2, kMaxRetryDelayMs);
}

}  // namespace pulsenet
