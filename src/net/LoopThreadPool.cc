#include "pulsenet/net/LoopThreadPool.h"

#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

LoopThreadPool::LoopThreadPool(EventLoop *baseloop)
    : _thread_count(0), _next_idx(0), _baseloop(baseloop) {}

void LoopThreadPool::SetThreadCount(int count) { _thread_count = count; }

void LoopThreadPool::Create() {
    if (_thread_count > 0) {
        _threads.clear();
        _loops.clear();
        _threads.reserve(_thread_count);
        _loops.reserve(_thread_count);
        for (int i = 0; i < _thread_count; i++) {
            std::unique_ptr<LoopThread> t(new LoopThread());
            _loops.push_back(t->GetLoop());
            _threads.push_back(std::move(t));
        }
    }
}

EventLoop *LoopThreadPool::NextLoop() {
    if (_loops.empty()) {
        return _baseloop;
    }
    EventLoop *loop = _loops[_next_idx];
    _next_idx = (_next_idx + 1) % static_cast<int>(_loops.size());
    return loop;
}

}  // namespace pulsenet
