#include "pulsenet/net/EventLoop.h"

#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <sys/eventfd.h>
#include <unistd.h>

#include "pulsenet/base/Log.h"

namespace pulsenet {

EventLoop::EventLoop()
    : _thread_id(std::this_thread::get_id()),
      _quit(false),
      _poller(),
      _event_fd(CreateEventFd()),
      _event_channel(new Channel(this, _event_fd)),
      _timer_wheel(this),
      _timer_queue(this) {
    _event_channel->SetReadCallback(std::bind(&EventLoop::ReadEventFd, this));
    _event_channel->EnableRead();
}

EventLoop::~EventLoop() {
    if (_event_channel) {
        _event_channel->Remove();
        _event_channel.reset();
    }
    if (_event_fd >= 0) {
        close(_event_fd);
        _event_fd = -1;
    }
}

void EventLoop::RunAllTask() {
    std::vector<Functor> functor;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _tasks.swap(functor);
    }
    for (auto &f : functor) {
        f();
    }
}

int EventLoop::CreateEventFd() {
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd < 0) {
        PULSENET_ERR_LOG("CREATE EVENTFD FAILED!!");
        abort();
    }
    return efd;
}

void EventLoop::ReadEventFd() {
    uint64_t res = 0;
    ssize_t ret = read(_event_fd, &res, sizeof(res));
    if (ret < 0) {
        if (errno == EINTR || errno == EAGAIN) {
            return;
        }
        PULSENET_ERR_LOG("READ EVENTFD FAILED!");
        abort();
    }
}

void EventLoop::WakeUpEventFd() {
    uint64_t val = 1;
    ssize_t ret = write(_event_fd, &val, sizeof(val));
    if (ret < 0) {
        if (errno == EINTR || errno == EAGAIN) {
            return;
        }
        PULSENET_ERR_LOG("WRITE EVENTFD FAILED!");
        abort();
    }
}

void EventLoop::Start() {
    _quit.store(false, std::memory_order_release);
    while (!_quit.load(std::memory_order_acquire)) {
        std::vector<Channel *> actives;
        _poller.Poll(&actives);
        for (auto &channel : actives) {
            channel->HandleEvent();
        }
        RunAllTask();
    }
}

void EventLoop::Stop() {
    _quit.store(true, std::memory_order_release);
    if (!IsInLoop()) {
        WakeUpEventFd();
    }
}

bool EventLoop::IsInLoop() const { return (_thread_id == std::this_thread::get_id()); }

void EventLoop::AssertInLoop() const { assert(_thread_id == std::this_thread::get_id()); }

void EventLoop::RunInLoop(const Functor &cb) {
    if (IsInLoop()) {
        cb();
        return;
    }
    QueueInLoop(cb);
}

void EventLoop::QueueInLoop(const Functor &cb) {
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _tasks.push_back(cb);
    }
    WakeUpEventFd();
}

void EventLoop::UpdateEvent(Channel *channel) { _poller.UpdateEvent(channel); }

void EventLoop::RemoveEvent(Channel *channel) { _poller.RemoveEvent(channel); }

void EventLoop::TimerAdd(uint64_t id, uint32_t delay, const TaskFunc &cb) {
    _timer_wheel.TimerAdd(id, delay, cb);
}

void EventLoop::TimerRefresh(uint64_t id) { _timer_wheel.TimerRefresh(id); }

void EventLoop::TimerCancel(uint64_t id) { _timer_wheel.TimerCancel(id); }

bool EventLoop::HasTimer(uint64_t id) const { return _timer_wheel.HasTimer(id); }

uint64_t EventLoop::RunAfterMs(uint64_t delay_ms, const TimerQueue::TimerCallback &cb) {
    return _timer_queue.AddTimer(delay_ms, cb, 0);
}

uint64_t EventLoop::RunEveryMs(uint64_t interval_ms, const TimerQueue::TimerCallback &cb) {
    return _timer_queue.AddTimer(interval_ms, cb, interval_ms);
}

void EventLoop::CancelTimer(uint64_t timer_id) { _timer_queue.Cancel(timer_id); }

}  // namespace pulsenet
