#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "pulsenet/net/Channel.h"

namespace pulsenet {

class EventLoop;

// 毫秒级高精度定时器队列（基于 CLOCK_MONOTONIC + timerfd + 有序集合）
// 用于 RPC 请求超时、客户端重连退避、心跳等高精度定时场景
class TimerQueue {
public:
    using TimerCallback = std::function<void()>;

private:
    struct TimerEntry {
        uint64_t id;
        int64_t expire_ms;
        uint64_t interval_ms;  // 0 表示一次性定时器，>0 表示周期定时器
        TimerCallback cb;
    };

    using ExpirationKey = std::pair<int64_t, uint64_t>;  // (expire_ms, timer_id)

    EventLoop *_loop;
    int _timerfd;
    std::unique_ptr<Channel> _timer_channel;
    std::atomic<uint64_t> _next_id;

    std::set<ExpirationKey> _expirations;
    std::unordered_map<uint64_t, TimerEntry> _timers;
    bool _calling_expired_timers;
    std::unordered_set<uint64_t> _canceling_timers;

private:
    static int CreateTimerFd();
    static int64_t NowMs();
    void ReadTimerFd();
    void ResetTimerFd(int64_t earliest_expire_ms);
    void HandleRead();

    void AddTimerInLoop(uint64_t id, uint64_t delay_ms, uint64_t interval_ms, TimerCallback cb);
    void CancelInLoop(uint64_t timer_id);

public:
    explicit TimerQueue(EventLoop *loop);
    ~TimerQueue();

    TimerQueue(const TimerQueue &) = delete;
    TimerQueue &operator=(const TimerQueue &) = delete;

    // 添加定时任务，返回唯一 timer_id（线程安全）
    uint64_t AddTimer(uint64_t delay_ms, const TimerCallback &cb, uint64_t interval_ms = 0);
    // 取消定时任务（线程安全，支持在回调内部自取消，幂等）
    void Cancel(uint64_t timer_id);
};

}  // namespace pulsenet
