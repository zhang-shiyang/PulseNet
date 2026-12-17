#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pulsenet {

// 固定大小日志缓冲区（默认 4MB），供双缓冲异步日志前端/后端复用
class FixedLogBuffer {
public:
    static constexpr size_t kBufferSize = 4 * 1024 * 1024;

private:
    char _data[kBufferSize];
    size_t _cur;

public:
    FixedLogBuffer() : _cur(0) {}
    FixedLogBuffer(const FixedLogBuffer &) = delete;
    FixedLogBuffer &operator=(const FixedLogBuffer &) = delete;

    void Append(const char *buf, size_t len) {
        if (Avail() >= len) {
            std::memcpy(_data + _cur, buf, len);
            _cur += len;
        }
    }

    const char *Data() const { return _data; }
    size_t Length() const { return _cur; }
    size_t Avail() const { return kBufferSize - _cur; }
    void Reset() { _cur = 0; }
};

// Muduo 风格双缓冲异步日志器：
// 前端多线程仅做内存 memcpy + 极短加锁；后台独立线程批量落盘，IO 线程零磁盘阻塞
class AsyncLogger {
private:
    using BufferPtr = std::unique_ptr<FixedLogBuffer>;
    using BufferVector = std::vector<BufferPtr>;

    std::string _filepath;
    int _flush_interval_sec;
    std::atomic<bool> _running;

    std::mutex _mutex;
    std::condition_variable _cond;
    BufferPtr _current_buf;
    BufferPtr _next_buf;
    BufferVector _buffers;

    std::thread _thread;
    std::atomic<uint64_t> _dropped_buffers;

private:
    void ThreadFunc();

public:
    explicit AsyncLogger(const std::string &filepath, int flush_interval_sec = 3);
    ~AsyncLogger();

    AsyncLogger(const AsyncLogger &) = delete;
    AsyncLogger &operator=(const AsyncLogger &) = delete;

    void Start();
    void Stop();
    void Append(const char *logline, size_t len);

    uint64_t DroppedBuffers() const;
};

}  // namespace pulsenet
