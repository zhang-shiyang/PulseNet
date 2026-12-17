#pragma once

#include <functional>

#include "pulsenet/net/Channel.h"
#include "pulsenet/net/Socket.h"

namespace pulsenet {

class EventLoop;

class Acceptor {
public:
    using AcceptCallback = std::function<void(int)>;

private:
    Socket _socket;
    EventLoop *_loop;
    Channel _channel;
    int _idle_fd;  // 预留占位 fd，用于 EMFILE（fd 耗尽）时优雅接收并关闭，避免 epoll LT 忙等
    AcceptCallback _accept_callback;

private:
    void HandleRead();
    static int CreateListenSocket(int port);

public:
    Acceptor(EventLoop *loop, int port);
    ~Acceptor();

    Acceptor(const Acceptor &) = delete;
    Acceptor &operator=(const Acceptor &) = delete;

    void SetAcceptCallback(const AcceptCallback &cb);
    void Listen();
};

}  // namespace pulsenet
