#pragma once

#include <cstdint>
#include <functional>
#include <unordered_map>

#include "pulsenet/net/Acceptor.h"
#include "pulsenet/net/Connection.h"
#include "pulsenet/net/EventLoop.h"
#include "pulsenet/net/LoopThreadPool.h"

namespace pulsenet {

class TcpServer {
public:
    using ConnectedCallback = std::function<void(const ConnectionPtr &)>;
    using MessageCallback = std::function<void(const ConnectionPtr &, Buffer *)>;
    using ClosedCallback = std::function<void(const ConnectionPtr &)>;
    using AnyEventCallback = std::function<void(const ConnectionPtr &)>;
    using WriteCompleteCallback = Connection::WriteCompleteCallback;
    using HighWaterMarkCallback = Connection::HighWaterMarkCallback;
    using Functor = std::function<void()>;

private:
    uint64_t _next_id;
    int _port;
    int _timeout;
    bool _enable_inactive_release;
    // _baseloop 先于 _acceptor / _pool / _conns 声明，保证析构时先回收连接与工作线程，最后释放主循环
    EventLoop _baseloop;
    Acceptor _acceptor;
    LoopThreadPool _pool;
    std::unordered_map<uint64_t, ConnectionPtr> _conns;

    ConnectedCallback _connected_callback;
    MessageCallback _message_callback;
    ClosedCallback _closed_callback;
    AnyEventCallback _event_callback;
    WriteCompleteCallback _write_complete_callback;
    HighWaterMarkCallback _high_water_mark_callback;
    size_t _high_water_mark;

private:
    void RunAfterInLoop(const Functor &task, int delay);
    void NewConnection(int fd);
    void RemoveConnectionInLoop(const ConnectionPtr &conn);
    void RemoveConnection(const ConnectionPtr &conn);

public:
    explicit TcpServer(int port);
    ~TcpServer();

    TcpServer(const TcpServer &) = delete;
    TcpServer &operator=(const TcpServer &) = delete;

    EventLoop *BaseLoop();

    void SetThreadCount(int count);
    void SetConnectedCallback(const ConnectedCallback &cb);
    void SetMessageCallback(const MessageCallback &cb);
    void SetClosedCallback(const ClosedCallback &cb);
    void SetAnyEventCallback(const AnyEventCallback &cb);
    void SetWriteCompleteCallback(const WriteCompleteCallback &cb);
    void SetHighWaterMarkCallback(const HighWaterMarkCallback &cb,
                                  size_t high_water_mark = Connection::kDefaultHighWaterMark);
    void EnableInactiveRelease(int timeout);

    void RunAfter(const Functor &task, int delay);
    uint64_t RunAfterMs(uint64_t delay_ms, const Functor &task);
    void Start();
    void Stop();
};

}  // namespace pulsenet
