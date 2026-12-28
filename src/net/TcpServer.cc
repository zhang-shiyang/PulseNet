#include "pulsenet/net/TcpServer.h"

#include <condition_variable>

#include "pulsenet/base/Log.h"

namespace pulsenet {

TcpServer::TcpServer(int port, const std::string &bind_ip)
    : _next_id(0),
      _port(port),
      _bind_ip(bind_ip.empty() ? "0.0.0.0" : bind_ip),
      _timeout(0),
      _enable_inactive_release(false),
      _multi_acceptor(false),
      _draining(false),
      _drain_timer_id(0),
      _pool(&_baseloop),
      _high_water_mark(Connection::kDefaultHighWaterMark),
      _max_send_buffer_size(0) {}

TcpServer::~TcpServer() {
    // 1. 先在所属工作线程中安全停止并销毁全部 worker acceptors，避免跨线程访问 Poller
    if (!_worker_acceptors.empty()) {
        std::mutex done_mtx;
        std::condition_variable done_cv;
        size_t remaining = 0;
        for (auto &wa : _worker_acceptors) {
            EventLoop *loop = wa.loop;
            Acceptor *raw = wa.acceptor.release();
            if (!raw) continue;
            if (loop->IsInLoop()) {
                raw->Stop();
                delete raw;
                continue;
            }
            {
                std::unique_lock<std::mutex> lock(done_mtx);
                ++remaining;
            }
            bool scheduled = loop->QueueInLoopIfLooping([raw, &done_mtx, &done_cv, &remaining]() {
                raw->Stop();
                delete raw;
                {
                    std::unique_lock<std::mutex> lock(done_mtx);
                    --remaining;
                    done_cv.notify_one();
                }
            });
            if (!scheduled) {
                raw->Stop();
                delete raw;
                std::unique_lock<std::mutex> lock(done_mtx);
                --remaining;
            }
        }
        std::unique_lock<std::mutex> lock(done_mtx);
        done_cv.wait(lock, [&]() { return remaining == 0; });
        _worker_acceptors.clear();
    }

    // 2. 同步等待各 IO 线程解除剩余连接对 TcpServer 的回调并触发释放，避免跨线程析构 UAF
    std::unordered_map<uint64_t, ConnectionPtr> remaining_conns;
    {
        std::unique_lock<std::mutex> lock(_conns_mutex);
        remaining_conns.swap(_conns);
    }
    if (!remaining_conns.empty()) {
        std::mutex done_mtx;
        std::condition_variable done_cv;
        size_t remaining = 0;
        for (auto &kv : remaining_conns) {
            if (!kv.second) continue;
            ConnectionPtr conn = kv.second;
            EventLoop *loop = conn->GetLoop();
            if (loop->IsInLoop()) {
                conn->SetSrvClosedCallback(nullptr);
                conn->Release();
                continue;
            }
            {
                std::unique_lock<std::mutex> lock(done_mtx);
                ++remaining;
            }
            bool scheduled = loop->QueueInLoopIfLooping([conn, &done_mtx, &done_cv, &remaining]() {
                conn->SetSrvClosedCallback(nullptr);
                conn->Release();
                {
                    std::unique_lock<std::mutex> lock(done_mtx);
                    --remaining;
                    done_cv.notify_one();
                }
            });
            if (!scheduled) {
                conn->SetSrvClosedCallback(nullptr);
                conn->Release();
                std::unique_lock<std::mutex> lock(done_mtx);
                --remaining;
            }
        }
        std::unique_lock<std::mutex> lock(done_mtx);
        done_cv.wait(lock, [&]() { return remaining == 0; });
    }
}

EventLoop *TcpServer::BaseLoop() { return &_baseloop; }

const Metrics &TcpServer::GetMetrics() const { return _metrics; }

MetricsSnapshot TcpServer::SnapshotMetrics() const { return _metrics.Snapshot(); }

std::string TcpServer::ExportPrometheusMetrics(const std::string &prefix) const {
    return _metrics.ToPrometheusText(prefix);
}

void TcpServer::RunAfterInLoop(const Functor &task, int delay) {
    uint64_t id = _next_id.fetch_add(1, std::memory_order_relaxed) + 1;
    _baseloop.TimerAdd(id, delay, task);
}

void TcpServer::NewConnection(int fd) { NewConnectionOnLoop(_pool.NextLoop(), fd); }

void TcpServer::NewConnectionOnLoop(EventLoop *io_loop, int fd) {
    uint64_t id = _next_id.fetch_add(1, std::memory_order_relaxed) + 1;
    ConnectionPtr conn(new Connection(io_loop, id, fd));
    conn->SetMetrics(&_metrics);
    conn->SetMessageCallback(_message_callback);
    conn->SetClosedCallback(_closed_callback);
    conn->SetConnectedCallback(_connected_callback);
    conn->SetAnyEventCallback(_event_callback);
    conn->SetWriteCompleteCallback(_write_complete_callback);
    if (_high_water_mark_callback) {
        conn->SetHighWaterMarkCallback(_high_water_mark_callback, _high_water_mark);
    }
    if (_max_send_buffer_size > 0) {
        conn->SetMaxSendBufferSize(_max_send_buffer_size);
    }
    conn->SetSrvClosedCallback(
        std::bind(&TcpServer::RemoveConnection, this, std::placeholders::_1));
    if (_enable_inactive_release) conn->EnableInactiveRelease(_timeout);
    {
        std::unique_lock<std::mutex> lock(_conns_mutex);
        _conns.insert(std::make_pair(id, conn));
    }
    conn->Established();
}

void TcpServer::RemoveConnection(const ConnectionPtr &conn) {
    uint64_t id = conn->Id();
    bool is_empty = false;
    {
        std::unique_lock<std::mutex> lock(_conns_mutex);
        auto it = _conns.find(id);
        if (it != _conns.end()) {
            _conns.erase(it);
        }
        is_empty = _conns.empty();
    }
    if (is_empty) {
        _baseloop.RunInLoop([this]() {
            if (_draining) {
                std::unique_lock<std::mutex> lock(_conns_mutex);
                if (_conns.empty()) {
                    if (_drain_timer_id != 0) {
                        _baseloop.CancelTimer(_drain_timer_id);
                        _drain_timer_id = 0;
                    }
                    _baseloop.Stop();
                }
            }
        });
    }
}

void TcpServer::StopAllAcceptors() {
    if (_main_acceptor) {
        _main_acceptor->Stop();
    }
    if (!_worker_acceptors.empty()) {
        std::mutex done_mtx;
        std::condition_variable done_cv;
        size_t remaining = 0;
        for (auto &wa : _worker_acceptors) {
            Acceptor *acc = wa.acceptor.get();
            if (!acc) continue;
            if (wa.loop->IsInLoop()) {
                acc->Stop();
                continue;
            }
            {
                std::unique_lock<std::mutex> lock(done_mtx);
                ++remaining;
            }
            bool scheduled = wa.loop->QueueInLoopIfLooping([acc, &done_mtx, &done_cv, &remaining]() {
                acc->Stop();
                {
                    std::unique_lock<std::mutex> lock(done_mtx);
                    --remaining;
                    done_cv.notify_one();
                }
            });
            if (!scheduled) {
                acc->Stop();
                std::unique_lock<std::mutex> lock(done_mtx);
                --remaining;
            }
        }
        std::unique_lock<std::mutex> lock(done_mtx);
        done_cv.wait(lock, [&]() { return remaining == 0; });
    }
}

void TcpServer::GracefulShutdownInLoop(uint64_t drain_timeout_ms) {
    if (_draining) return;
    _draining = true;
    StopAllAcceptors();

    bool is_empty = false;
    {
        std::unique_lock<std::mutex> lock(_conns_mutex);
        is_empty = _conns.empty();
    }
    if (is_empty) {
        _baseloop.Stop();
        return;
    }
    _drain_timer_id = _baseloop.RunAfterMs(drain_timeout_ms, [this]() {
        _drain_timer_id = 0;
        // 排干超时兜底：主动触发仍滞留的连接释放，随后退出主循环
        std::vector<ConnectionPtr> lingering;
        {
            std::unique_lock<std::mutex> lock(_conns_mutex);
            lingering.reserve(_conns.size());
            for (auto &kv : _conns) {
                if (kv.second) lingering.push_back(kv.second);
            }
        }
        for (auto &conn : lingering) {
            conn->Release();
        }
        _baseloop.Stop();
    });
}

void TcpServer::SetThreadCount(int count) { _pool.SetThreadCount(count); }

void TcpServer::SetBindIp(const std::string &ip) {
    if (!ip.empty()) _bind_ip = ip;
}

void TcpServer::SetMaxSendBufferSize(size_t max_bytes) { _max_send_buffer_size = max_bytes; }

void TcpServer::EnableMultiAcceptor(bool enable) { _multi_acceptor = enable; }

void TcpServer::EnableCpuAffinity(bool enable) { _pool.EnableCpuAffinity(enable); }

void TcpServer::SetConnectedCallback(const ConnectedCallback &cb) { _connected_callback = cb; }

void TcpServer::SetMessageCallback(const MessageCallback &cb) { _message_callback = cb; }

void TcpServer::SetClosedCallback(const ClosedCallback &cb) { _closed_callback = cb; }

void TcpServer::SetAnyEventCallback(const AnyEventCallback &cb) { _event_callback = cb; }

void TcpServer::SetWriteCompleteCallback(const WriteCompleteCallback &cb) {
    _write_complete_callback = cb;
}

void TcpServer::SetHighWaterMarkCallback(const HighWaterMarkCallback &cb, size_t high_water_mark) {
    _high_water_mark_callback = cb;
    _high_water_mark = high_water_mark;
}

void TcpServer::EnableInactiveRelease(int timeout) {
    _timeout = timeout;
    _enable_inactive_release = true;
}

void TcpServer::RunAfter(const Functor &task, int delay) {
    _baseloop.RunInLoop(std::bind(&TcpServer::RunAfterInLoop, this, task, delay));
}

uint64_t TcpServer::RunAfterMs(uint64_t delay_ms, const Functor &task) {
    return _baseloop.RunAfterMs(delay_ms, task);
}

void TcpServer::Start() {
    _pool.Create();
    const auto &worker_loops = _pool.AllLoops();
    if (_multi_acceptor && !worker_loops.empty()) {
        // Seastar 风格多核无中心模式：每个工作线程独立监听同一端口（SO_REUSEPORT）
        _worker_acceptors.reserve(worker_loops.size());
        for (EventLoop *loop : worker_loops) {
            std::unique_ptr<Acceptor> acc(new Acceptor(loop, _port, true, _bind_ip));
            acc->SetMetrics(&_metrics);
            acc->SetAcceptCallback(
                std::bind(&TcpServer::NewConnectionOnLoop, this, loop, std::placeholders::_1));
            Acceptor *raw = acc.get();
            _worker_acceptors.push_back(WorkerAcceptor{loop, std::move(acc)});
            loop->RunInLoop([raw]() { raw->Listen(); });
        }
    } else {
        // 经典主从 Reactor 模式：主线程单 Acceptor 接收并分发
        _main_acceptor.reset(new Acceptor(&_baseloop, _port, false, _bind_ip));
        _main_acceptor->SetMetrics(&_metrics);
        _main_acceptor->SetAcceptCallback(
            std::bind(&TcpServer::NewConnection, this, std::placeholders::_1));
        _main_acceptor->Listen();
    }
    _baseloop.Start();
}

void TcpServer::Stop() { _baseloop.Stop(); }

void TcpServer::GracefulShutdown(uint64_t drain_timeout_ms) {
    _baseloop.QueueInLoop(std::bind(&TcpServer::GracefulShutdownInLoop, this, drain_timeout_ms));
}

}  // namespace pulsenet
