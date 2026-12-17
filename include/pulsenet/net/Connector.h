#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "pulsenet/net/Channel.h"

namespace pulsenet {

class EventLoop;

// 非阻塞异步连接器：负责异步 connect()、EPOLLOUT 就绪与 SO_ERROR 校验、指数退避重连
class Connector : public std::enable_shared_from_this<Connector> {
public:
    using NewConnectionCallback = std::function<void(int sockfd)>;

private:
    enum State { kDisconnected, kConnecting, kConnected };

    static constexpr uint64_t kDefaultInitRetryDelayMs = 500;
    static constexpr uint64_t kMaxRetryDelayMs = 30000;

    EventLoop *_loop;
    std::string _server_ip;
    uint16_t _server_port;
    std::atomic<bool> _connect;
    State _state;
    std::unique_ptr<Channel> _channel;
    uint64_t _init_retry_delay_ms;
    uint64_t _retry_delay_ms;
    uint64_t _retry_timer_id;
    NewConnectionCallback _new_conn_callback;

private:
    void StartInLoop();
    void StopInLoop();
    void Connect();
    void Connecting(int sockfd);
    void HandleWrite();
    void HandleError();
    void Retry(int sockfd);
    int RemoveAndResetChannel();

public:
    Connector(EventLoop *loop, const std::string &ip, uint16_t port);
    ~Connector();

    Connector(const Connector &) = delete;
    Connector &operator=(const Connector &) = delete;

    void SetNewConnectionCallback(const NewConnectionCallback &cb);
    void SetInitRetryDelayMs(uint64_t delay_ms);

    void Start();    // 可跨线程调用
    void Restart();  // 必须在所属 EventLoop 线程中调用
    void Stop();     // 可跨线程调用
};

}  // namespace pulsenet
