#pragma once

#include <memory>
#include <vector>

#include "pulsenet/net/LoopThread.h"

namespace pulsenet {

class EventLoop;

class LoopThreadPool {
private:
    int _thread_count;
    int _next_idx;
    EventLoop *_baseloop;
    std::vector<std::unique_ptr<LoopThread>> _threads;
    std::vector<EventLoop *> _loops;

public:
    explicit LoopThreadPool(EventLoop *baseloop);
    ~LoopThreadPool() = default;

    LoopThreadPool(const LoopThreadPool &) = delete;
    LoopThreadPool &operator=(const LoopThreadPool &) = delete;

    void SetThreadCount(int count);
    void Create();
    EventLoop *NextLoop();
};

}  // namespace pulsenet
