#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "pulsenet/base/Metrics.h"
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
    struct WorkerAcceptor {
        EventLoop *loop;
        std::unique_ptr<Acceptor> acceptor;
    };

    std::atomic<uint64_t> _next_id;
    int _port;
    std::string _bind_ip;
    int _timeout;
    bool _enable_inactive_release;
    bool _multi_acceptor;
    bool _draining;
    uint64_t _drain_timer_id;
    Metrics _metrics;

    // 严格约束成员声明顺序，确保逆序析构安全：
    // 先释放 _conns 与 _worker_acceptors -> 再停止 _pool 工作线程 -> 再释放 _main_acceptor -> 最后释放 _baseloop
    EventLoop _baseloop;
    std::unique_ptr<Acceptor> _main_acceptor;
    LoopThreadPool _pool;
    std::vector<WorkerAcceptor> _worker_acceptors;
    std::mutex _conns_mutex;
    std::unordered_map<uint64_t, ConnectionPtr> _conns;

    ConnectedCallback _connected_callback;
    MessageCallback _message_callback;
    ClosedCallback _closed_callback;
    AnyEventCallback _event_callback;
    WriteCompleteCallback _write_complete_callback;
    HighWaterMarkCallback _high_water_mark_callback;
    size_t _high_water_mark;
    size_t _max_send_buffer_size;

private:
    void RunAfterInLoop(const Functor &task, int delay);
    void NewConnection(int fd);
    void NewConnectionOnLoop(EventLoop *io_loop, int fd);
    void RemoveConnection(const ConnectionPtr &conn);
    void StopAllAcceptors();
    void GracefulShutdownInLoop(uint64_t drain_timeout_ms);

public:
    explicit TcpServer(int port, const std::string &bind_ip = "0.0.0.0");
    ~TcpServer();

    TcpServer(const TcpServer &) = delete;
    TcpServer &operator=(const TcpServer &) = delete;

    EventLoop *BaseLoop();
    const Metrics &GetMetrics() const;
    MetricsSnapshot SnapshotMetrics() const;
    std::string ExportPrometheusMetrics(const std::string &prefix = "pulsenet") const;

    void SetThreadCount(int count);
    void SetBindIp(const std::string &ip);
    // 设置单连接发送缓冲区硬上限（0 表示不限），超限时强制断开慢连接防 OOM
    void SetMaxSendBufferSize(size_t max_bytes);
    // 开启 Seastar 风格多核无中心分片：每个工作线程各自挂载 SO_REUSEPORT Acceptor，
    // 由内核直接哈希分发新连接，消除主线程单点建连瓶颈（须在 Start() 前调用）
    void EnableMultiAcceptor(bool enable = true);
    // 开启工作线程 CPU 亲和性绑核（须在 Start() 前调用）
    void EnableCpuAffinity(bool enable = true);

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
    // 优雅排干停机：立即停止接受新连接，等待已有连接的在途请求处理完毕（或到达最大超时）后退出
    void GracefulShutdown(uint64_t drain_timeout_ms = 5000);
};

}  // namespace pulsenet
