#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "pulsenet/net/Channel.h"
#include "pulsenet/net/Poller.h"
#include "pulsenet/net/TimerQueue.h"
#include "pulsenet/net/TimerWheel.h"

namespace pulsenet {

class EventLoop {
public:
    using Functor = std::function<void()>;

private:
    std::thread::id _thread_id;
    std::atomic<bool> _quit;
    std::atomic<bool> _looping;
    // _poller 必须先于 _event_channel 和 _timer_wheel 声明，
    // 确保析构时所有 Channel 先从 Poller 注销，最后再关闭 epfd
    Poller _poller;
    int _event_fd;
    std::unique_ptr<Channel> _event_channel;
    std::vector<Functor> _tasks;
    std::mutex _mutex;
    TimerWheel _timer_wheel;
    TimerQueue _timer_queue;

private:
    void RunAllTask();
    static int CreateEventFd();
    void ReadEventFd();
    void WakeUpEventFd();

public:
    EventLoop();
    ~EventLoop();

    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    void Start();
    void Stop();

    bool IsInLoop() const;
    bool IsLooping() const;
    void AssertInLoop() const;

    void RunInLoop(const Functor &cb);
    void QueueInLoop(const Functor &cb);
    // 若循环仍在运行则入队并返回 true（保证在 Start() 返回前执行完毕）；否则返回 false
    bool QueueInLoopIfLooping(const Functor &cb);

    void UpdateEvent(Channel *channel);
    void RemoveEvent(Channel *channel);

    void TimerAdd(uint64_t id, uint32_t delay, const TaskFunc &cb);
    void TimerRefresh(uint64_t id);
    void TimerCancel(uint64_t id);
    bool HasTimer(uint64_t id) const;

    // 毫秒级高精度定时器接口（适合 RPC 超时、重连退避、心跳）
    uint64_t RunAfterMs(uint64_t delay_ms, const TimerQueue::TimerCallback &cb);
    uint64_t RunEveryMs(uint64_t interval_ms, const TimerQueue::TimerCallback &cb);
    void CancelTimer(uint64_t timer_id);
};

}  // namespace pulsenet
