#include "pulsenet/net/TimerWheel.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/timerfd.h>
#include <unistd.h>

#include "pulsenet/base/Log.h"
#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

TimerTask::TimerTask(uint64_t id, uint32_t delay, const TaskFunc &cb)
    : _id(id), _timeout(delay), _canceled(false), _task_cb(cb) {}

TimerTask::~TimerTask() {
    if (_canceled == false && _task_cb) _task_cb();
    if (_release) _release();
}

void TimerTask::Cancel() { _canceled = true; }

void TimerTask::SetRelease(const ReleaseFunc &cb) { _release = cb; }

uint32_t TimerTask::DelayTime() const { return _timeout; }

TimerWheel::TimerWheel(EventLoop *loop)
    : _tick(0),
      _capacity(60),
      _wheel(_capacity),
      _loop(loop),
      _timerfd(CreateTimerFd()),
      _timer_channel(new Channel(_loop, _timerfd)) {
    _timer_channel->SetReadCallback(std::bind(&TimerWheel::OnTime, this));
    _timer_channel->EnableRead();
}

TimerWheel::~TimerWheel() {
    // 析构前先取消全部待执行任务，避免 EventLoop 退出时误触发外部回调
    for (auto &bucket : _wheel) {
        for (auto &task : bucket) {
            if (task) task->Cancel();
        }
        bucket.clear();
    }
    _timers.clear();

    if (_timer_channel) {
        _timer_channel->Remove();
        _timer_channel.reset();
    }
    if (_timerfd >= 0) {
        close(_timerfd);
        _timerfd = -1;
    }
}

void TimerWheel::RemoveTimer(uint64_t id) {
    auto it = _timers.find(id);
    // 仅当条目已过期时才删除，避免旧的已取消 TimerTask 析构时误删同 id 新注册的任务
    if (it != _timers.end() && it->second.expired()) {
        _timers.erase(it);
    }
}

int TimerWheel::CreateTimerFd() {
    int timerfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timerfd < 0) {
        PULSENET_ERR_LOG("TIMERFD CREATE FAILED!");
        abort();
    }
    struct itimerspec itime;
    std::memset(&itime, 0, sizeof(itime));
    itime.it_value.tv_sec = 1;
    itime.it_value.tv_nsec = 0;
    itime.it_interval.tv_sec = 1;
    itime.it_interval.tv_nsec = 0;
    timerfd_settime(timerfd, 0, &itime, nullptr);
    return timerfd;
}

int TimerWheel::ReadTimerFd() {
    uint64_t times = 0;
    ssize_t ret = read(_timerfd, &times, sizeof(times));
    if (ret < 0) {
        if (errno == EAGAIN || errno == EINTR) {
            return 0;
        }
        PULSENET_ERR_LOG("READ TIMERFD FAILED!");
        abort();
    }
    return static_cast<int>(times);
}

void TimerWheel::RunTimerTask() {
    _tick = (_tick + 1) % _capacity;
    _wheel[_tick].clear();
}

void TimerWheel::OnTime() {
    int times = ReadTimerFd();
    for (int i = 0; i < times; i++) {
        RunTimerTask();
    }
}

void TimerWheel::TimerAddInLoop(uint64_t id, uint32_t delay, const TaskFunc &cb) {
    if (delay == 0) delay = 1;
    if (static_cast<int>(delay) >= _capacity) {
        delay = static_cast<uint32_t>(_capacity - 1);
    }
    PtrTask pt(new TimerTask(id, delay, cb));
    pt->SetRelease(std::bind(&TimerWheel::RemoveTimer, this, id));
    int pos = (_tick + static_cast<int>(delay)) % _capacity;
    _wheel[pos].push_back(pt);
    _timers[id] = WeakTask(pt);
}

void TimerWheel::TimerRefreshInLoop(uint64_t id) {
    auto it = _timers.find(id);
    if (it == _timers.end()) {
        return;
    }
    PtrTask pt = it->second.lock();
    if (!pt) {
        _timers.erase(it);
        return;
    }
    int delay = static_cast<int>(pt->DelayTime());
    int pos = (_tick + delay) % _capacity;
    _wheel[pos].push_back(pt);
}

void TimerWheel::TimerCancelInLoop(uint64_t id) {
    auto it = _timers.find(id);
    if (it == _timers.end()) {
        return;
    }
    PtrTask pt = it->second.lock();
    if (pt) pt->Cancel();
    // 立即从 _timers 移除，确保取消后 HasTimer(id) 立刻返回 false，支持同 id 重新启用定时
    _timers.erase(it);
}

void TimerWheel::TimerAdd(uint64_t id, uint32_t delay, const TaskFunc &cb) {
    _loop->RunInLoop(std::bind(&TimerWheel::TimerAddInLoop, this, id, delay, cb));
}

void TimerWheel::TimerRefresh(uint64_t id) {
    _loop->RunInLoop(std::bind(&TimerWheel::TimerRefreshInLoop, this, id));
}

void TimerWheel::TimerCancel(uint64_t id) {
    _loop->RunInLoop(std::bind(&TimerWheel::TimerCancelInLoop, this, id));
}

bool TimerWheel::HasTimer(uint64_t id) const {
    _loop->AssertInLoop();
    auto it = _timers.find(id);
    return it != _timers.end() && !it->second.expired();
}

}  // namespace pulsenet
