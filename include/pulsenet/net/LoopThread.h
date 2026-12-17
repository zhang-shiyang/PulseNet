#pragma once

#include <condition_variable>
#include <mutex>
#include <thread>

namespace pulsenet {

class EventLoop;

class LoopThread {
private:
    std::mutex _mutex;
    std::condition_variable _cond;
    EventLoop *_loop;
    bool _exiting;
    std::thread _thread;

private:
    void ThreadEntry();

public:
    LoopThread();
    ~LoopThread();

    LoopThread(const LoopThread &) = delete;
    LoopThread &operator=(const LoopThread &) = delete;

    EventLoop *GetLoop();
};

}  // namespace pulsenet
