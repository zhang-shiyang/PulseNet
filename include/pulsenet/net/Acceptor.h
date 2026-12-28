#pragma once

#include <functional>
#include <string>

#include "pulsenet/net/Channel.h"
#include "pulsenet/net/Socket.h"

namespace pulsenet {

class EventLoop;
class Metrics;

class Acceptor {
public:
    using AcceptCallback = std::function<void(int)>;

private:
    Socket _socket;
    EventLoop *_loop;
    Channel _channel;
    int _idle_fd;  // 预留占位 fd，用于 EMFILE（fd 耗尽）时优雅接收并关闭，避免 epoll LT 忙等
    Metrics *_metrics;
    AcceptCallback _accept_callback;

private:
    void HandleRead();
    static int CreateListenSocket(int port, bool reuse_port, const std::string &ip);

public:
    Acceptor(EventLoop *loop, int port, bool reuse_port = false, const std::string &ip = "0.0.0.0");
    ~Acceptor();

    Acceptor(const Acceptor &) = delete;
    Acceptor &operator=(const Acceptor &) = delete;

    void SetAcceptCallback(const AcceptCallback &cb);
    void SetMetrics(Metrics *metrics);
    void Listen();
    void Stop();
};

}  // namespace pulsenet
