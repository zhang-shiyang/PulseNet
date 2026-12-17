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
    bool _cpu_affinity;
    EventLoop *_baseloop;
    std::vector<std::unique_ptr<LoopThread>> _threads;
    std::vector<EventLoop *> _loops;

public:
    explicit LoopThreadPool(EventLoop *baseloop);
    ~LoopThreadPool() = default;

    LoopThreadPool(const LoopThreadPool &) = delete;
    LoopThreadPool &operator=(const LoopThreadPool &) = delete;

    void SetThreadCount(int count);
    void EnableCpuAffinity(bool enable = true);
    void Create();
    EventLoop *NextLoop();
    const std::vector<EventLoop *> &AllLoops() const;
};

}  // namespace pulsenet
