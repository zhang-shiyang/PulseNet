#include "pulsenet/net/LoopThread.h"

#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

LoopThread::LoopThread()
    : _loop(nullptr), _exiting(false), _thread(std::thread(&LoopThread::ThreadEntry, this)) {}

LoopThread::~LoopThread() {
    EventLoop *loop = nullptr;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _exiting = true;
        _cond.wait(lock, [&]() { return _loop != nullptr; });
        loop = _loop;
    }
    if (loop != nullptr) {
        loop->Stop();
    }
    if (_thread.joinable()) {
        _thread.join();
    }
}

void LoopThread::ThreadEntry() {
    EventLoop loop;
    bool should_start = true;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _loop = &loop;
        should_start = !_exiting;
        _cond.notify_all();
    }
    if (should_start) {
        loop.Start();
    }
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _loop = nullptr;
    }
}

EventLoop *LoopThread::GetLoop() {
    EventLoop *loop = nullptr;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _cond.wait(lock, [&]() { return _loop != nullptr || _exiting; });
        loop = _loop;
    }
    return loop;
}

}  // namespace pulsenet
