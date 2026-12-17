#include "pulsenet/base/AsyncLogger.h"

#include <cassert>
#include <chrono>
#include <cstdio>

namespace pulsenet {

constexpr size_t FixedLogBuffer::kBufferSize;

AsyncLogger::AsyncLogger(const std::string &filepath, int flush_interval_sec)
    : _filepath(filepath),
      _flush_interval_sec(flush_interval_sec > 0 ? flush_interval_sec : 3),
      _running(false),
      _current_buf(new FixedLogBuffer()),
      _next_buf(new FixedLogBuffer()),
      _dropped_buffers(0) {
    _buffers.reserve(16);
}

AsyncLogger::~AsyncLogger() {
    if (_running.load(std::memory_order_acquire)) {
        Stop();
    }
}

void AsyncLogger::Start() {
    bool expected = false;
    if (!_running.compare_exchange_strong(expected, true)) {
        return;
    }
    _thread = std::thread(&AsyncLogger::ThreadFunc, this);
}

void AsyncLogger::Stop() {
    bool expected = true;
    if (!_running.compare_exchange_strong(expected, false)) {
        return;
    }
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _cond.notify_all();
    }
    if (_thread.joinable()) {
        _thread.join();
    }
}

void AsyncLogger::Append(const char *logline, size_t len) {
    if (len == 0 || len > FixedLogBuffer::kBufferSize) return;
    std::unique_lock<std::mutex> lock(_mutex);
    if (_current_buf->Avail() >= len) {
        _current_buf->Append(logline, len);
    } else {
        _buffers.push_back(std::move(_current_buf));
        if (_next_buf) {
            _current_buf = std::move(_next_buf);
        } else {
            _current_buf.reset(new FixedLogBuffer());
        }
        _current_buf->Append(logline, len);
        _cond.notify_one();
    }
}

uint64_t AsyncLogger::DroppedBuffers() const {
    return _dropped_buffers.load(std::memory_order_relaxed);
}

void AsyncLogger::ThreadFunc() {
    FILE *fp = std::fopen(_filepath.c_str(), "ab");
    if (!fp) {
        fp = stdout;
    }

    BufferPtr new_buf1(new FixedLogBuffer());
    BufferPtr new_buf2(new FixedLogBuffer());
    BufferVector buffers_to_write;
    buffers_to_write.reserve(16);

    while (true) {
        {
            std::unique_lock<std::mutex> lock(_mutex);
            if (_buffers.empty() && _running.load(std::memory_order_acquire)) {
                _cond.wait_for(lock, std::chrono::seconds(_flush_interval_sec), [&]() {
                    return !_buffers.empty() || !_running.load(std::memory_order_acquire);
                });
            }

            if (_current_buf && _current_buf->Length() > 0) {
                _buffers.push_back(std::move(_current_buf));
                _current_buf = std::move(new_buf1);
            }
            buffers_to_write.swap(_buffers);
            if (!_next_buf && new_buf2) {
                _next_buf = std::move(new_buf2);
            }
        }

        // 过载保护：若积压超过 25 块（100MB），保留前 2 块丢弃多余块，防止磁盘卡顿撑爆内存
        if (buffers_to_write.size() > 25) {
            uint64_t dropped = static_cast<uint64_t>(buffers_to_write.size() - 2);
            _dropped_buffers.fetch_add(dropped, std::memory_order_relaxed);
            char warn_msg[128];
            int n = std::snprintf(warn_msg, sizeof(warn_msg),
                                  "[WARN] AsyncLogger dropped %llu full buffers due to overload\n",
                                  static_cast<unsigned long long>(dropped));
            if (n > 0) {
                std::fwrite(warn_msg, 1, static_cast<size_t>(n), fp);
            }
            buffers_to_write.erase(buffers_to_write.begin() + 2, buffers_to_write.end());
        }

        for (const auto &buf : buffers_to_write) {
            if (buf && buf->Length() > 0) {
                std::fwrite(buf->Data(), 1, buf->Length(), fp);
            }
        }
        if (!buffers_to_write.empty()) {
            std::fflush(fp);
        }

        // 复用已写完的缓冲区，避免频繁 new/delete 4MB 内存
        if (buffers_to_write.size() > 2) {
            buffers_to_write.resize(2);
        }
        if (!new_buf1) {
            if (!buffers_to_write.empty()) {
                new_buf1 = std::move(buffers_to_write.back());
                buffers_to_write.pop_back();
                new_buf1->Reset();
            } else {
                new_buf1.reset(new FixedLogBuffer());
            }
        }
        if (!new_buf2) {
            if (!buffers_to_write.empty()) {
                new_buf2 = std::move(buffers_to_write.back());
                buffers_to_write.pop_back();
                new_buf2->Reset();
            } else {
                new_buf2.reset(new FixedLogBuffer());
            }
        }
        buffers_to_write.clear();

        if (!_running.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(_mutex);
            bool has_more = !_buffers.empty() || (_current_buf && _current_buf->Length() > 0);
            if (!has_more) {
                break;
            }
        }
    }

    std::fflush(fp);
    if (fp != stdout) {
        std::fclose(fp);
    }
}

}  // namespace pulsenet
