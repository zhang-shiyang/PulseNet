#include "pulsenet/net/TcpServer.h"

#include <signal.h>

#include "pulsenet/base/Log.h"

namespace pulsenet {

namespace {
class IgnoreSigPipe {
public:
    IgnoreSigPipe() {
        PULSENET_DBG_LOG("SIGPIPE INIT");
        signal(SIGPIPE, SIG_IGN);
    }
};

IgnoreSigPipe g_ignore_sigpipe;
}  // namespace

TcpServer::TcpServer(int port)
    : _next_id(0),
      _port(port),
      _timeout(0),
      _enable_inactive_release(false),
      _acceptor(&_baseloop, port),
      _pool(&_baseloop),
      _high_water_mark(Connection::kDefaultHighWaterMark) {
    _acceptor.SetAcceptCallback(std::bind(&TcpServer::NewConnection, this, std::placeholders::_1));
    _acceptor.Listen();
}

TcpServer::~TcpServer() {
    // 解除剩余连接对 TcpServer 的回调并清空表，防止析构期间悬空回调
    for (auto &kv : _conns) {
        if (kv.second) {
            kv.second->SetSrvClosedCallback(nullptr);
            kv.second->Release();
        }
    }
    _conns.clear();
}

EventLoop *TcpServer::BaseLoop() { return &_baseloop; }

void TcpServer::RunAfterInLoop(const Functor &task, int delay) {
    _next_id++;
    _baseloop.TimerAdd(_next_id, delay, task);
}

void TcpServer::NewConnection(int fd) {
    _next_id++;
    ConnectionPtr conn(new Connection(_pool.NextLoop(), _next_id, fd));
    conn->SetMessageCallback(_message_callback);
    conn->SetClosedCallback(_closed_callback);
    conn->SetConnectedCallback(_connected_callback);
    conn->SetAnyEventCallback(_event_callback);
    conn->SetWriteCompleteCallback(_write_complete_callback);
    if (_high_water_mark_callback) {
        conn->SetHighWaterMarkCallback(_high_water_mark_callback, _high_water_mark);
    }
    conn->SetSrvClosedCallback(
        std::bind(&TcpServer::RemoveConnection, this, std::placeholders::_1));
    if (_enable_inactive_release) conn->EnableInactiveRelease(_timeout);
    _conns.insert(std::make_pair(_next_id, conn));
    conn->Established();
}

void TcpServer::RemoveConnectionInLoop(const ConnectionPtr &conn) {
    uint64_t id = conn->Id();
    auto it = _conns.find(id);
    if (it != _conns.end()) {
        _conns.erase(it);
    }
}

void TcpServer::RemoveConnection(const ConnectionPtr &conn) {
    _baseloop.RunInLoop(std::bind(&TcpServer::RemoveConnectionInLoop, this, conn));
}

void TcpServer::SetThreadCount(int count) { _pool.SetThreadCount(count); }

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
    _baseloop.Start();
}

void TcpServer::Stop() { _baseloop.Stop(); }

}  // namespace pulsenet
