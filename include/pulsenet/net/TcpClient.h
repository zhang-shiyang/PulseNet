#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "pulsenet/net/Connection.h"
#include "pulsenet/net/Connector.h"

namespace pulsenet {

class EventLoop;

// 事件驱动的非阻塞 TCP 客户端（基于 EventLoop + Connector + Connection）
// 可配合 LoopThread 直接适配 RPC 客户端
class TcpClient {
public:
    using ConnectedCallback = Connection::ConnectedCallback;
    using MessageCallback = Connection::MessageCallback;
    using ClosedCallback = Connection::ClosedCallback;
    using AnyEventCallback = Connection::AnyEventCallback;

private:
    EventLoop *_loop;
    std::shared_ptr<Connector> _connector;
    std::atomic<bool> _retry;
    std::atomic<bool> _connect;
    uint64_t _next_conn_id;

    mutable std::mutex _mutex;
    ConnectionPtr _connection;

    ConnectedCallback _connected_callback;
    MessageCallback _message_callback;
    ClosedCallback _closed_callback;
    AnyEventCallback _event_callback;

private:
    void NewConnection(int sockfd);
    void RemoveConnection(const ConnectionPtr &conn);

public:
    TcpClient(EventLoop *loop, const std::string &ip, uint16_t port);
    ~TcpClient();

    TcpClient(const TcpClient &) = delete;
    TcpClient &operator=(const TcpClient &) = delete;

    void Connect();
    void Disconnect();
    void Stop();

    void EnableRetry();
    bool Retry() const;
    void SetInitRetryDelayMs(uint64_t delay_ms);

    EventLoop *GetLoop() const;
    ConnectionPtr GetConnection() const;
    bool Connected() const;

    void SetConnectedCallback(const ConnectedCallback &cb);
    void SetMessageCallback(const MessageCallback &cb);
    void SetClosedCallback(const ClosedCallback &cb);
    void SetAnyEventCallback(const AnyEventCallback &cb);
};

}  // namespace pulsenet
