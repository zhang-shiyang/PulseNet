#include "pulsenet/net/Connection.h"

#include <cassert>
#include <cerrno>
#include <utility>

#include "pulsenet/base/Log.h"
#include "pulsenet/base/Metrics.h"
#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

constexpr size_t Connection::kDefaultHighWaterMark;

Connection::Connection(EventLoop *loop, uint64_t conn_id, int sockfd)
    : _conn_id(conn_id),
      _sockfd(sockfd),
      _enable_inactive_release(false),
      _loop(loop),
      _status(CONNECTING),
      _socket(_sockfd),
      _channel(loop, _sockfd),
      _high_water_mark(kDefaultHighWaterMark),
      _max_send_buffer_size(0),
      _metrics(nullptr),
      _counted_open(false) {
    _channel.SetCloseCallback(std::bind(&Connection::HandleClose, this));
    _channel.SetEventCallback(std::bind(&Connection::HandleEvent, this));
    _channel.SetReadCallback(std::bind(&Connection::HandleRead, this));
    _channel.SetWriteCallback(std::bind(&Connection::HandleWrite, this));
    _channel.SetErrorCallback(std::bind(&Connection::HandleError, this));
}

Connection::~Connection() { PULSENET_DBG_LOG("RELEASE CONNECTION:%p", this); }

int Connection::Fd() const { return _sockfd; }

uint64_t Connection::Id() const { return _conn_id; }

EventLoop *Connection::GetLoop() const { return _loop; }

bool Connection::Connected() const { return (_status.load(std::memory_order_acquire) == CONNECTED); }

void Connection::SetTcpNoDelay(bool on) { _socket.SetTcpNoDelay(on); }

void Connection::SetMetrics(Metrics *metrics) { _metrics = metrics; }

void Connection::SetContext(const Any &context) { _context = context; }

Any *Connection::GetContext() { return &_context; }

void Connection::SetConnectedCallback(const ConnectedCallback &cb) { _connected_callback = cb; }

void Connection::SetMessageCallback(const MessageCallback &cb) { _message_callback = cb; }

void Connection::SetClosedCallback(const ClosedCallback &cb) { _closed_callback = cb; }

void Connection::SetAnyEventCallback(const AnyEventCallback &cb) { _event_callback = cb; }

void Connection::SetWriteCompleteCallback(const WriteCompleteCallback &cb) {
    _write_complete_callback = cb;
}

void Connection::SetHighWaterMarkCallback(const HighWaterMarkCallback &cb, size_t high_water_mark) {
    _high_water_mark_callback = cb;
    _high_water_mark = high_water_mark;
}

void Connection::SetMaxSendBufferSize(size_t max_bytes) { _max_send_buffer_size = max_bytes; }

void Connection::SetSrvClosedCallback(const ClosedCallback &cb) { _server_closed_callback = cb; }

void Connection::HandleRead() {
    ConnectionPtr guard = shared_from_this();
    int saved_errno = 0;
    ssize_t ret = _in_buffer.ReadFd(_sockfd, &saved_errno);
    if (ret == 0) {
        // 对端正常关闭（FIN）
        ShutdownInLoop();
        return;
    }
    if (ret < 0) {
        if (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK || saved_errno == EINTR) {
            return;
        }
        ShutdownInLoop();
        return;
    }
    if (ret > 0 && _metrics) {
        _metrics->AddBytesRead(static_cast<uint64_t>(ret));
        _metrics->IncMessagesReceived();
    }
    if (_in_buffer.ReadableSize() > 0 && _message_callback) {
        _message_callback(guard, &_in_buffer);
    }
}

void Connection::HandleWrite() {
    ConnectionPtr guard = shared_from_this();
    ssize_t ret = _socket.NonBlockSend(_out_buffer.ReadPosition(), _out_buffer.ReadableSize());
    if (ret < 0) {
        if (_in_buffer.ReadableSize() > 0 && _message_callback) {
            _message_callback(guard, &_in_buffer);
        }
        Release();
        return;
    }
    if (ret > 0) {
        if (_metrics) _metrics->AddBytesWritten(static_cast<uint64_t>(ret));
        _out_buffer.MoveReadOffset(static_cast<uint64_t>(ret));
    }
    if (_out_buffer.ReadableSize() == 0) {
        _channel.DisableWrite();
        if (_write_complete_callback) {
            auto cb = _write_complete_callback;
            _loop->QueueInLoop([guard, cb]() { cb(guard); });
        }
        if (_status.load(std::memory_order_acquire) == DISCONNECTING) {
            Release();
            return;
        }
    }
}

void Connection::HandleClose() {
    ConnectionPtr guard = shared_from_this();
    if (_in_buffer.ReadableSize() > 0 && _message_callback) {
        _message_callback(guard, &_in_buffer);
    }
    Release();
}

void Connection::HandleError() { HandleClose(); }

void Connection::HandleEvent() {
    if (_status.load(std::memory_order_acquire) == DISCONNECTED) {
        return;
    }
    ConnectionPtr guard = shared_from_this();
    if (_enable_inactive_release) {
        _loop->TimerRefresh(_conn_id);
    }
    if (_event_callback) {
        _event_callback(guard);
    }
}

void Connection::EstablishedInLoop() {
    assert(_status.load(std::memory_order_acquire) == CONNECTING);
    _status.store(CONNECTED, std::memory_order_release);
    if (_metrics && !_counted_open) {
        _counted_open = true;
        _metrics->OnConnectionOpened();
    }
    _channel.EnableRead();
    if (_connected_callback) _connected_callback(shared_from_this());
}

void Connection::ReleaseInLoop() {
    // 幂等保护：防止 HandleError / HandleClose / 定时器并发重复释放
    if (_status.load(std::memory_order_acquire) == DISCONNECTED) {
        return;
    }
    ConnectionPtr guard = shared_from_this();
    _status.store(DISCONNECTED, std::memory_order_release);
    if (_metrics && _counted_open) {
        _counted_open = false;
        _metrics->OnConnectionClosed();
    }
    _channel.Remove();
    _socket.Close();
    if (_loop->HasTimer(_conn_id)) CancelInactiveReleaseInLoop();
    if (_closed_callback) _closed_callback(guard);
    if (_server_closed_callback) _server_closed_callback(guard);
}

void Connection::SendInLoop(const char *data, size_t len) {
    if (_status.load(std::memory_order_acquire) == DISCONNECTED || len == 0) return;

    size_t remaining = len;
    const char *cursor = data;

    // 发送快路径：输出缓冲区为空且未开启 EPOLLOUT 时直接尝试一次非阻塞发送，
    // 省去一次缓冲区拷贝和一次 epoll_wait(EPOLLOUT) 往返
    if (!_channel.Writable() && _out_buffer.ReadableSize() == 0) {
        ssize_t nwrote = _socket.NonBlockSend(cursor, remaining);
        if (nwrote < 0) {
            Release();
            return;
        }
        if (nwrote > 0 && _metrics) {
            _metrics->AddBytesWritten(static_cast<uint64_t>(nwrote));
        }
        remaining -= static_cast<size_t>(nwrote);
        cursor += nwrote;
        if (remaining == 0) {
            if (_write_complete_callback) {
                ConnectionPtr guard = shared_from_this();
                auto cb = _write_complete_callback;
                _loop->QueueInLoop([guard, cb]() { cb(guard); });
            }
            return;
        }
    }

    size_t old_len = static_cast<size_t>(_out_buffer.ReadableSize());
    if (_max_send_buffer_size > 0 && old_len + remaining > _max_send_buffer_size) {
        PULSENET_ERR_LOG("CONNECTION %lu SEND BUFFER EXCEEDED HARD CAP (%zu > %zu), RELEASING!",
                         static_cast<unsigned long>(_conn_id), old_len + remaining,
                         _max_send_buffer_size);
        Release();
        return;
    }
    if (old_len < _high_water_mark && old_len + remaining >= _high_water_mark) {
        if (_metrics) _metrics->IncHighWaterMarkTriggers();
        if (_high_water_mark_callback) {
            ConnectionPtr guard = shared_from_this();
            size_t new_len = old_len + remaining;
            auto cb = _high_water_mark_callback;
            _loop->QueueInLoop([guard, cb, new_len]() { cb(guard, new_len); });
        }
    }

    _out_buffer.WriteAndPush(cursor, remaining);
    if (!_channel.Writable()) {
        _channel.EnableWrite();
    }
}

void Connection::ShutdownInLoop() {
    ConnStatus cur = _status.load(std::memory_order_acquire);
    if (cur == DISCONNECTED || cur == DISCONNECTING) return;
    _status.store(DISCONNECTING, std::memory_order_release);
    if (_in_buffer.ReadableSize() > 0) {
        if (_message_callback) _message_callback(shared_from_this(), &_in_buffer);
    }
    if (_out_buffer.ReadableSize() > 0) {
        if (!_channel.Writable()) {
            _channel.EnableWrite();
        }
    }
    if (_out_buffer.ReadableSize() == 0) {
        Release();
    }
}

void Connection::EnableInactiveReleaseInLoop(int sec) {
    if (_status.load(std::memory_order_acquire) == DISCONNECTED) return;
    _enable_inactive_release = true;
    if (_loop->HasTimer(_conn_id)) {
        _loop->TimerRefresh(_conn_id);
        return;
    }
    // 定时器回调使用 weak_ptr，避免与 TimerWheel 产生循环引用或悬空 this
    std::weak_ptr<Connection> weak_self = shared_from_this();
    _loop->TimerAdd(_conn_id, static_cast<uint32_t>(sec), [weak_self]() {
        if (auto self = weak_self.lock()) {
            if (self->_metrics) self->_metrics->IncInactiveTimeouts();
            self->Release();
        }
    });
}

void Connection::CancelInactiveReleaseInLoop() {
    _enable_inactive_release = false;
    if (_loop->HasTimer(_conn_id)) {
        _loop->TimerCancel(_conn_id);
    }
}

void Connection::UpgradeInLoop(const Any &context, const ConnectedCallback &conn,
                               const MessageCallback &msg, const ClosedCallback &closed,
                               const AnyEventCallback &event) {
    _context = context;
    _connected_callback = conn;
    _message_callback = msg;
    _closed_callback = closed;
    _event_callback = event;
}

void Connection::Established() {
    ConnectionPtr self = shared_from_this();
    _loop->RunInLoop([self]() { self->EstablishedInLoop(); });
}

void Connection::Send(const char *data, size_t len) {
    if (len == 0) return;
    if (_loop->IsInLoop()) {
        SendInLoop(data, len);
        return;
    }
    ConnectionPtr self = shared_from_this();
    std::string payload(data, len);
    _loop->QueueInLoop([self, payload]() { self->SendInLoop(payload.data(), payload.size()); });
}

void Connection::Send(const std::string &data) { Send(data.data(), data.size()); }

void Connection::Shutdown() {
    ConnectionPtr self = shared_from_this();
    _loop->RunInLoop([self]() { self->ShutdownInLoop(); });
}

void Connection::Release() {
    ConnectionPtr self = shared_from_this();
    // 若所属 EventLoop 仍在运行则排队到循环内释放（避免在 HandleEvent 栈中自毁）；
    // 若 EventLoop 已经停止（如单线程 TcpServer 退出后析构），直接执行 ReleaseInLoop 完成回调与指标收尾
    if (!_loop->QueueInLoopIfLooping([self]() { self->ReleaseInLoop(); })) {
        self->ReleaseInLoop();
    }
}

void Connection::EnableInactiveRelease(int sec) {
    ConnectionPtr self = shared_from_this();
    _loop->RunInLoop([self, sec]() { self->EnableInactiveReleaseInLoop(sec); });
}

void Connection::CancelInactiveRelease() {
    ConnectionPtr self = shared_from_this();
    _loop->RunInLoop([self]() { self->CancelInactiveReleaseInLoop(); });
}

void Connection::Upgrade(const Any &context, const ConnectedCallback &conn,
                         const MessageCallback &msg, const ClosedCallback &closed,
                         const AnyEventCallback &event) {
    _loop->AssertInLoop();
    ConnectionPtr self = shared_from_this();
    // 使用 QueueInLoop 推迟到当前回调栈退出后再替换回调，避免在 OnMessage 内原地销毁正在执行的 std::function
    _loop->QueueInLoop(
        [self, context, conn, msg, closed, event]() {
            self->UpgradeInLoop(context, conn, msg, closed, event);
        });
}

}  // namespace pulsenet
