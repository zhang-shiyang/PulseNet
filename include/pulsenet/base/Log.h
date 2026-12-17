#pragma once

#include <atomic>
#include <cstdio>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>

#include "pulsenet/base/AsyncLogger.h"

namespace pulsenet {

enum class LogLevel {
    kDebug = 0,
    kInfo = 1,
    kError = 2,
    kOff = 3,
};

using LogOutputFunc = std::function<void(const char *, size_t)>;

inline std::atomic<int> &GlobalLogLevel() {
    static std::atomic<int> level(static_cast<int>(LogLevel::kInfo));
    return level;
}

inline void SetLogLevel(LogLevel level) {
    GlobalLogLevel().store(static_cast<int>(level), std::memory_order_relaxed);
}

inline LogLevel GetLogLevel() {
    return static_cast<LogLevel>(GlobalLogLevel().load(std::memory_order_relaxed));
}

namespace detail {

inline std::mutex &LogOutputMutex() {
    static std::mutex mtx;
    return mtx;
}

inline LogOutputFunc &GlobalLogOutput() {
    static LogOutputFunc output;
    return output;
}

inline std::atomic<AsyncLogger *> &ActiveAsyncLogger() {
    static std::atomic<AsyncLogger *> ptr(nullptr);
    return ptr;
}

inline std::unique_ptr<AsyncLogger> &GlobalAsyncLogger() {
    static std::unique_ptr<AsyncLogger> logger;
    return logger;
}

inline void WriteLogLine(const char *data, size_t len) {
    if (len == 0) return;
    // 无锁快路径：若已开启异步日志，直接投递到双缓冲，免去额外锁与 std::function 拷贝
    AsyncLogger *async_logger = ActiveAsyncLogger().load(std::memory_order_acquire);
    if (async_logger != nullptr) {
        async_logger->Append(data, len);
        return;
    }
    LogOutputFunc custom_out;
    {
        std::unique_lock<std::mutex> lock(LogOutputMutex());
        custom_out = GlobalLogOutput();
    }
    if (custom_out) {
        custom_out(data, len);
    } else {
        std::fwrite(data, 1, len, stdout);
    }
}

}  // namespace detail

inline void SetLogOutput(const LogOutputFunc &func) {
    std::unique_lock<std::mutex> lock(detail::LogOutputMutex());
    detail::GlobalLogOutput() = func;
}

inline void EnableAsyncLogging(const std::string &filepath, int flush_interval_sec = 3) {
    std::unique_lock<std::mutex> lock(detail::LogOutputMutex());
    detail::ActiveAsyncLogger().store(nullptr, std::memory_order_release);
    if (detail::GlobalAsyncLogger()) {
        detail::GlobalAsyncLogger()->Stop();
    }
    detail::GlobalAsyncLogger().reset(new AsyncLogger(filepath, flush_interval_sec));
    detail::GlobalAsyncLogger()->Start();
    detail::ActiveAsyncLogger().store(detail::GlobalAsyncLogger().get(), std::memory_order_release);
}

inline void DisableAsyncLogging() {
    std::unique_ptr<AsyncLogger> old_logger;
    {
        std::unique_lock<std::mutex> lock(detail::LogOutputMutex());
        detail::ActiveAsyncLogger().store(nullptr, std::memory_order_release);
        old_logger = std::move(detail::GlobalAsyncLogger());
    }
    if (old_logger) {
        old_logger->Stop();
    }
}

}  // namespace pulsenet

#define PULSENET_LOG(level, tag, format, ...)                                                           \
    do {                                                                                                \
        if (static_cast<int>(level) < static_cast<int>(::pulsenet::GetLogLevel())) break;               \
        time_t __pulsenet_t = time(nullptr);                                                            \
        struct tm __pulsenet_ltm;                                                                       \
        localtime_r(&__pulsenet_t, &__pulsenet_ltm);                                                    \
        char __pulsenet_time_buf[32] = {0};                                                             \
        strftime(__pulsenet_time_buf, sizeof(__pulsenet_time_buf) - 1, "%H:%M:%S", &__pulsenet_ltm);    \
        char __pulsenet_log_buf[1024];                                                                  \
        int __pulsenet_n = std::snprintf(__pulsenet_log_buf, sizeof(__pulsenet_log_buf),                \
                                         "[%s %p %s %s:%d] " format "\n", tag, (void *)pthread_self(),  \
                                         __pulsenet_time_buf, __FILE__, __LINE__, ##__VA_ARGS__);       \
        if (__pulsenet_n > 0) {                                                                         \
            size_t __pulsenet_len = static_cast<size_t>(__pulsenet_n) < sizeof(__pulsenet_log_buf)      \
                                        ? static_cast<size_t>(__pulsenet_n)                             \
                                        : sizeof(__pulsenet_log_buf) - 1;                               \
            ::pulsenet::detail::WriteLogLine(__pulsenet_log_buf, __pulsenet_len);                       \
        }                                                                                               \
    } while (0)

#define PULSENET_DBG_LOG(format, ...) \
    PULSENET_LOG(::pulsenet::LogLevel::kDebug, "DBG", format, ##__VA_ARGS__)
#define PULSENET_INF_LOG(format, ...) \
    PULSENET_LOG(::pulsenet::LogLevel::kInfo, "INF", format, ##__VA_ARGS__)
#define PULSENET_ERR_LOG(format, ...) \
    PULSENET_LOG(::pulsenet::LogLevel::kError, "ERR", format, ##__VA_ARGS__)
