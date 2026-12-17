#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "pulsenet/net/Channel.h"

namespace pulsenet {

class EventLoop;

using TaskFunc = std::function<void()>;
using ReleaseFunc = std::function<void()>;

class TimerTask {
private:
    uint64_t _id;          // 定时器任务对象 ID
    uint32_t _timeout;     // 定时任务的超时时间
    bool _canceled;        // false-未取消，true-已取消
    TaskFunc _task_cb;     // 定时器对象要执行的定时任务
    ReleaseFunc _release;  // 用于删除 TimerWheel 中保存的定时器对象信息

public:
    TimerTask(uint64_t id, uint32_t delay, const TaskFunc &cb);
    ~TimerTask();

    void Cancel();
    void SetRelease(const ReleaseFunc &cb);
    uint32_t DelayTime() const;
};

class TimerWheel {
private:
    using WeakTask = std::weak_ptr<TimerTask>;
    using PtrTask = std::shared_ptr<TimerTask>;

    int _tick;      // 当前秒针
    int _capacity;  // 表盘最大槽数
    std::vector<std::vector<PtrTask>> _wheel;
    std::unordered_map<uint64_t, WeakTask> _timers;

    EventLoop *_loop;
    int _timerfd;
    std::unique_ptr<Channel> _timer_channel;

private:
    void RemoveTimer(uint64_t id);
    static int CreateTimerFd();
    int ReadTimerFd();
    void RunTimerTask();
    void OnTime();

    void TimerAddInLoop(uint64_t id, uint32_t delay, const TaskFunc &cb);
    void TimerRefreshInLoop(uint64_t id);
    void TimerCancelInLoop(uint64_t id);

public:
    explicit TimerWheel(EventLoop *loop);
    ~TimerWheel();

    TimerWheel(const TimerWheel &) = delete;
    TimerWheel &operator=(const TimerWheel &) = delete;

    void TimerAdd(uint64_t id, uint32_t delay, const TaskFunc &cb);
    void TimerRefresh(uint64_t id);
    void TimerCancel(uint64_t id);
    bool HasTimer(uint64_t id) const;
};

}  // namespace pulsenet
