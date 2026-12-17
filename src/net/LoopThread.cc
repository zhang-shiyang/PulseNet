#include "pulsenet/net/LoopThread.h"

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

LoopThread::LoopThread(int cpu_id)
    : _loop(nullptr),
      _exiting(false),
      _cpu_id(cpu_id),
      _thread(std::thread(&LoopThread::ThreadEntry, this)) {}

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
    if (_cpu_id >= 0) {
        long num_cpus = sysconf(_SC_NPROCESSORS_ONLN);
        if (num_cpus > 0) {
            cpu_set_t cpuset;
            CPU_ZERO(&cpuset);
            CPU_SET(_cpu_id % static_cast<int>(num_cpus), &cpuset);
            pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
        }
    }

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
