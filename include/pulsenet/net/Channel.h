#pragma once

#include <cstdint>
#include <functional>

namespace pulsenet {

class EventLoop;

class Channel {
public:
    using EventCallback = std::function<void()>;

private:
    int _fd;
    EventLoop *_loop;
    uint32_t _events;   // 当前需要监控的事件
    uint32_t _revents;  // 当前连接触发的事件

    EventCallback _read_callback;
    EventCallback _write_callback;
    EventCallback _error_callback;
    EventCallback _close_callback;
    EventCallback _event_callback;

public:
    Channel(EventLoop *loop, int fd);
    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;

    int Fd() const;
    uint32_t Events() const;
    void SetREvents(uint32_t events);

    void SetReadCallback(const EventCallback &cb);
    void SetWriteCallback(const EventCallback &cb);
    void SetErrorCallback(const EventCallback &cb);
    void SetCloseCallback(const EventCallback &cb);
    void SetEventCallback(const EventCallback &cb);

    bool Readable() const;
    bool Writable() const;

    void EnableRead();
    void EnableWrite();
    void DisableRead();
    void DisableWrite();
    void DisableAll();

    void Remove();
    void Update();
    void HandleEvent();
};

}  // namespace pulsenet
