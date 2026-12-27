#include "pulsenet/net/TcpClient.h"

#include <condition_variable>

#include "pulsenet/base/Log.h"
#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

TcpClient::TcpClient(EventLoop *loop, const std::string &ip, uint16_t port)
    : _loop(loop),
      _connector(std::make_shared<Connector>(loop, ip, port)),
      _retry(false),
      _connect(false),
      _next_conn_id(1) {
    _connector->SetNewConnectionCallback(
        std::bind(&TcpClient::NewConnection, this, std::placeholders::_1));
}

TcpClient::~TcpClient() {
    _retry.store(false, std::memory_order_release);
    _connect.store(false, std::memory_order_release);

    ConnectionPtr conn;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        conn = _connection;
        _connection.reset();
    }

    std::shared_ptr<Connector> connector = _connector;
    auto cleanup = [connector, conn]() {
        connector->SetNewConnectionCallback(nullptr);
        connector->Stop();
        if (conn) {
            conn->SetSrvClosedCallback(nullptr);
            conn->SetClosedCallback(nullptr);
            conn->Release();
        }
    };

    if (_loop->IsInLoop()) {
        cleanup();
    } else {
        std::mutex done_mtx;
        std::condition_variable done_cv;
        bool done = false;
        bool scheduled = _loop->QueueInLoopIfLooping([&cleanup, &done_mtx, &done_cv, &done]() {
            cleanup();
            {
                std::unique_lock<std::mutex> lock(done_mtx);
                done = true;
                done_cv.notify_one();
            }
        });
        if (scheduled) {
            std::unique_lock<std::mutex> lock(done_mtx);
            done_cv.wait(lock, [&]() { return done; });
        } else {
            // EventLoop 已停止，不存在并发 IO 线程回调竞争，直接安全收尾
            cleanup();
        }
    }
}

void TcpClient::Connect() {
    _connect.store(true, std::memory_order_release);
    _connector->Start();
}

void TcpClient::Disconnect() {
    _connect.store(false, std::memory_order_release);
    ConnectionPtr conn;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        conn = _connection;
    }
    if (conn) {
        conn->Shutdown();
    }
}

void TcpClient::Stop() {
    _connect.store(false, std::memory_order_release);
    _connector->Stop();
}

void TcpClient::EnableRetry() { _retry.store(true, std::memory_order_release); }

bool TcpClient::Retry() const { return _retry.load(std::memory_order_acquire); }

void TcpClient::SetInitRetryDelayMs(uint64_t delay_ms) {
    _connector->SetInitRetryDelayMs(delay_ms);
}

EventLoop *TcpClient::GetLoop() const { return _loop; }

ConnectionPtr TcpClient::GetConnection() const {
    std::unique_lock<std::mutex> lock(_mutex);
    return _connection;
}

bool TcpClient::Connected() const {
    ConnectionPtr conn = GetConnection();
    return conn && conn->Connected();
}

void TcpClient::SetConnectedCallback(const ConnectedCallback &cb) { _connected_callback = cb; }

void TcpClient::SetMessageCallback(const MessageCallback &cb) { _message_callback = cb; }

void TcpClient::SetClosedCallback(const ClosedCallback &cb) { _closed_callback = cb; }

void TcpClient::SetAnyEventCallback(const AnyEventCallback &cb) { _event_callback = cb; }

void TcpClient::NewConnection(int sockfd) {
    _loop->AssertInLoop();
    uint64_t conn_id = _next_conn_id++;
    ConnectionPtr conn(new Connection(_loop, conn_id, sockfd));
    conn->SetConnectedCallback(_connected_callback);
    conn->SetMessageCallback(_message_callback);
    conn->SetClosedCallback(_closed_callback);
    conn->SetAnyEventCallback(_event_callback);
    conn->SetSrvClosedCallback(
        std::bind(&TcpClient::RemoveConnection, this, std::placeholders::_1));
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _connection = conn;
    }
    conn->Established();
}

void TcpClient::RemoveConnection(const ConnectionPtr &conn) {
    _loop->AssertInLoop();
    {
        std::unique_lock<std::mutex> lock(_mutex);
        if (_connection == conn) {
            _connection.reset();
        }
    }
    if (_retry.load(std::memory_order_acquire) && _connect.load(std::memory_order_acquire)) {
        PULSENET_DBG_LOG("TCPCLIENT RECONNECTING...");
        _connector->Restart();
    }
}

}  // namespace pulsenet
