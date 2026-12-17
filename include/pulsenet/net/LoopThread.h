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
    int _cpu_id;
    std::thread _thread;

private:
    void ThreadEntry();

public:
    explicit LoopThread(int cpu_id = -1);
    ~LoopThread();

    LoopThread(const LoopThread &) = delete;
    LoopThread &operator=(const LoopThread &) = delete;

    EventLoop *GetLoop();
};

}  // namespace pulsenet
