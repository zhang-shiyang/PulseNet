#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "pulsenet/base/Any.h"
#include "pulsenet/base/Buffer.h"
#include "pulsenet/net/Channel.h"
#include "pulsenet/net/Socket.h"

namespace pulsenet {

class EventLoop;
class Metrics;
class Connection;

// DISCONNECTED -- 连接关闭状态；   CONNECTING -- 连接建立成功-待处理状态
// CONNECTED -- 连接建立完成，可以通信；  DISCONNECTING -- 待关闭状态
enum ConnStatus { DISCONNECTED, CONNECTING, CONNECTED, DISCONNECTING };

using ConnectionPtr = std::shared_ptr<Connection>;

class Connection : public std::enable_shared_from_this<Connection> {
public:
    using ConnectedCallback = std::function<void(const ConnectionPtr &)>;
    using MessageCallback = std::function<void(const ConnectionPtr &, Buffer *)>;
    using ClosedCallback = std::function<void(const ConnectionPtr &)>;
    using AnyEventCallback = std::function<void(const ConnectionPtr &)>;
    using WriteCompleteCallback = std::function<void(const ConnectionPtr &)>;
    using HighWaterMarkCallback = std::function<void(const ConnectionPtr &, size_t)>;

    static constexpr size_t kDefaultHighWaterMark = 64 * 1024 * 1024;  // 64MB

private:
    uint64_t _conn_id;
    int _sockfd;
    bool _enable_inactive_release;
    EventLoop *_loop;
    std::atomic<ConnStatus> _status;
    Socket _socket;
    Channel _channel;
    Buffer _in_buffer;
    Buffer _out_buffer;
    Any _context;
    size_t _high_water_mark;
    size_t _max_send_buffer_size;
    Metrics *_metrics;
    bool _counted_open;

    ConnectedCallback _connected_callback;
    MessageCallback _message_callback;
    ClosedCallback _closed_callback;
    AnyEventCallback _event_callback;
    WriteCompleteCallback _write_complete_callback;
    HighWaterMarkCallback _high_water_mark_callback;
    ClosedCallback _server_closed_callback;

private:
    void HandleRead();
    void HandleWrite();
    void HandleClose();
    void HandleError();
    void HandleEvent();

    void EstablishedInLoop();
    void ReleaseInLoop();
    void SendInLoop(const char *data, size_t len);
    void ShutdownInLoop();
    void EnableInactiveReleaseInLoop(int sec);
    void CancelInactiveReleaseInLoop();
    void UpgradeInLoop(const Any &context, const ConnectedCallback &conn,
                       const MessageCallback &msg, const ClosedCallback &closed,
                       const AnyEventCallback &event);

public:
    Connection(EventLoop *loop, uint64_t conn_id, int sockfd);
    ~Connection();

    int Fd() const;
    uint64_t Id() const;
    EventLoop *GetLoop() const;
    bool Connected() const;

    void SetTcpNoDelay(bool on);
    void SetMetrics(Metrics *metrics);
    void SetContext(const Any &context);
    Any *GetContext();

    void SetConnectedCallback(const ConnectedCallback &cb);
    void SetMessageCallback(const MessageCallback &cb);
    void SetClosedCallback(const ClosedCallback &cb);
    void SetAnyEventCallback(const AnyEventCallback &cb);
    void SetWriteCompleteCallback(const WriteCompleteCallback &cb);
    void SetHighWaterMarkCallback(const HighWaterMarkCallback &cb,
                                  size_t high_water_mark = kDefaultHighWaterMark);
    // 设置发送缓冲区硬上限（0 表示不限）；超过上限立即强制断开慢死连接以防止 OOM
    void SetMaxSendBufferSize(size_t max_bytes);
    void SetSrvClosedCallback(const ClosedCallback &cb);

    void Established();
    void Send(const char *data, size_t len);
    void Send(const std::string &data);
    void Shutdown();
    void Release();
    void EnableInactiveRelease(int sec);
    void CancelInactiveRelease();
    void Upgrade(const Any &context, const ConnectedCallback &conn, const MessageCallback &msg,
                 const ClosedCallback &closed, const AnyEventCallback &event);
};

}  // namespace pulsenet
