#include "pulsenet/net/TimerQueue.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sys/timerfd.h>
#include <unistd.h>
#include <vector>

#include "pulsenet/base/Log.h"
#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

TimerQueue::TimerQueue(EventLoop *loop)
    : _loop(loop),
      _timerfd(CreateTimerFd()),
      _timer_channel(new Channel(_loop, _timerfd)),
      _next_id(1),
      _calling_expired_timers(false) {
    _timer_channel->SetReadCallback(std::bind(&TimerQueue::HandleRead, this));
    _timer_channel->EnableRead();
}

TimerQueue::~TimerQueue() {
    _expirations.clear();
    _timers.clear();
    _canceling_timers.clear();
    if (_timer_channel) {
        _timer_channel->Remove();
        _timer_channel.reset();
    }
    if (_timerfd >= 0) {
        close(_timerfd);
        _timerfd = -1;
    }
}

int TimerQueue::CreateTimerFd() {
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (fd < 0) {
        PULSENET_ERR_LOG("TIMERQUEUE TIMERFD CREATE FAILED: %s", strerror(errno));
        abort();
    }
    return fd;
}

int64_t TimerQueue::NowMs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void TimerQueue::ReadTimerFd() {
    uint64_t howmany = 0;
    ssize_t n = read(_timerfd, &howmany, sizeof(howmany));
    if (n < 0 && errno != EAGAIN && errno != EINTR) {
        PULSENET_ERR_LOG("TIMERQUEUE READ FAILED: %s", strerror(errno));
    }
}

void TimerQueue::ResetTimerFd(int64_t earliest_expire_ms) {
    int64_t diff_ms = earliest_expire_ms - NowMs();
    if (diff_ms < 1) {
        diff_ms = 1;  // timerfd 设为 0 会停止定时，至少设为 1ms 立即触发
    }
    struct itimerspec new_val;
    std::memset(&new_val, 0, sizeof(new_val));
    new_val.it_value.tv_sec = diff_ms / 1000;
    new_val.it_value.tv_nsec = (diff_ms % 1000) * 1000000L;
    if (timerfd_settime(_timerfd, 0, &new_val, nullptr) < 0) {
        PULSENET_ERR_LOG("TIMERQUEUE SETTIME FAILED: %s", strerror(errno));
    }
}

void TimerQueue::HandleRead() {
    ReadTimerFd();
    int64_t now = NowMs();

    // 先收集所有已到期任务，再逐一回调，避免回调内增删定时器导致迭代器失效
    std::vector<TimerEntry> expired;
    while (!_expirations.empty() && _expirations.begin()->first <= now) {
        auto key = *_expirations.begin();
        _expirations.erase(_expirations.begin());
        auto it = _timers.find(key.second);
        if (it != _timers.end()) {
            expired.push_back(std::move(it->second));
            _timers.erase(it);
        }
    }

    _calling_expired_timers = true;
    _canceling_timers.clear();
    for (auto &entry : expired) {
        if (entry.cb) {
            entry.cb();
        }
    }
    _calling_expired_timers = false;

    for (auto &entry : expired) {
        if (entry.interval_ms > 0 && _canceling_timers.find(entry.id) == _canceling_timers.end()) {
            int64_t next_expire = NowMs() + static_cast<int64_t>(entry.interval_ms);
            entry.expire_ms = next_expire;
            _expirations.insert(std::make_pair(next_expire, entry.id));
            _timers[entry.id] = std::move(entry);
        }
    }
    _canceling_timers.clear();

    if (!_expirations.empty()) {
        ResetTimerFd(_expirations.begin()->first);
    }
}

void TimerQueue::AddTimerInLoop(uint64_t id, uint64_t delay_ms, uint64_t interval_ms,
                                TimerCallback cb) {
    int64_t expire_ms = NowMs() + static_cast<int64_t>(delay_ms);
    bool earliest_changed = _expirations.empty() || expire_ms < _expirations.begin()->first;

    TimerEntry entry{id, expire_ms, interval_ms, std::move(cb)};
    _expirations.insert(std::make_pair(expire_ms, id));
    _timers[id] = std::move(entry);

    if (earliest_changed) {
        ResetTimerFd(expire_ms);
    }
}

void TimerQueue::CancelInLoop(uint64_t timer_id) {
    auto it = _timers.find(timer_id);
    if (it != _timers.end()) {
        _expirations.erase(std::make_pair(it->second.expire_ms, timer_id));
        _timers.erase(it);
    } else if (_calling_expired_timers) {
        _canceling_timers.insert(timer_id);
    }
}

uint64_t TimerQueue::AddTimer(uint64_t delay_ms, const TimerCallback &cb, uint64_t interval_ms) {
    uint64_t id = _next_id.fetch_add(1, std::memory_order_relaxed);
    _loop->RunInLoop(std::bind(&TimerQueue::AddTimerInLoop, this, id, delay_ms, interval_ms, cb));
    return id;
}

void TimerQueue::Cancel(uint64_t timer_id) {
    if (_loop->IsInLoop()) {
        // 若正在触发回调，需同步记录到 _canceling_timers 阻止周期任务重入；
        // 否则若当前 _timers 中尚未查到（可能是其他线程刚 AddTimer 还在任务队列排队），
        // 退化为 QueueInLoop 保证排在 AddTimerInLoop 之后执行
        if (_calling_expired_timers || _timers.find(timer_id) != _timers.end()) {
            CancelInLoop(timer_id);
        } else {
            _loop->QueueInLoop(std::bind(&TimerQueue::CancelInLoop, this, timer_id));
        }
        return;
    }
    _loop->QueueInLoop(std::bind(&TimerQueue::CancelInLoop, this, timer_id));
}

}  // namespace pulsenet
