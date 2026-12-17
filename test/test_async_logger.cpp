#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "pulsenet/base/Log.h"

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            abort();                                                                        \
        }                                                                                   \
    } while (0)

namespace {

size_t CountFileLines(const std::string &path) {
    std::ifstream ifs(path);
    CHECK(ifs.is_open());
    size_t lines = 0;
    std::string line;
    while (std::getline(ifs, line)) {
        lines++;
    }
    return lines;
}

// 1. 正确性测试：4 线程并发通过 PULSENET_INF_LOG 写入 100,000 条日志，校验零丢失
void TestAsyncLoggerCorrectness() {
    const std::string log_path = "/tmp/pulsenet_async_correctness.log";
    unlink(log_path.c_str());

    const int kThreads = 4;
    const int kPerThread = 25000;
    const size_t kTotal = static_cast<size_t>(kThreads * kPerThread);

    pulsenet::SetLogLevel(pulsenet::LogLevel::kInfo);
    pulsenet::EnableAsyncLogging(log_path, 1);

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t, kPerThread]() {
            for (int i = 0; i < kPerThread; ++i) {
                PULSENET_INF_LOG("worker=%d seq=%d payload=pulsenet-async-log-check", t, i);
            }
        });
    }
    for (auto &th : workers) th.join();

    // DisableAsyncLogging 会等待后台线程把内存中剩余日志全部刷盘
    pulsenet::DisableAsyncLogging();

    size_t actual_lines = CountFileLines(log_path);
    printf("[TestAsyncCorrectness] expected=%zu actual=%zu\n", kTotal, actual_lines);
    CHECK(actual_lines == kTotal);
    unlink(log_path.c_str());
}

// 2. 性能对比压测：4 线程并发写 200,000 条（~100B/条）日志，对比同步 fflush vs 双缓冲异步
void BenchmarkSyncVsAsync() {
    const int kThreads = 4;
    const int kPerThread = 50000;
    const size_t kTotal = static_cast<size_t>(kThreads * kPerThread);
    const std::string sample(96, 'L');
    const std::string line = sample + "\n";

    // A. 同步落盘（加锁 fwrite + fflush，模拟同步安全日志）
    const std::string sync_path = "/tmp/pulsenet_bench_sync.log";
    unlink(sync_path.c_str());
    double sync_sec = 0.0;
    {
        FILE *fp = std::fopen(sync_path.c_str(), "wb");
        CHECK(fp != nullptr);
        std::mutex mtx;
        std::vector<std::thread> workers;
        auto t0 = std::chrono::steady_clock::now();
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&]() {
                for (int i = 0; i < kPerThread; ++i) {
                    std::unique_lock<std::mutex> lock(mtx);
                    std::fwrite(line.data(), 1, line.size(), fp);
                    std::fflush(fp);
                }
            });
        }
        for (auto &th : workers) th.join();
        auto t1 = std::chrono::steady_clock::now();
        std::fclose(fp);
        sync_sec = std::chrono::duration<double>(t1 - t0).count();
    }
    unlink(sync_path.c_str());

    // B. PulseNet 双缓冲异步日志（前端仅 memcpy，后台批量刷盘）
    const std::string async_path = "/tmp/pulsenet_bench_async.log";
    unlink(async_path.c_str());
    double async_frontend_sec = 0.0;
    double async_total_sec = 0.0;
    {
        pulsenet::AsyncLogger logger(async_path, 3);
        logger.Start();
        std::vector<std::thread> workers;
        auto t0 = std::chrono::steady_clock::now();
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&]() {
                for (int i = 0; i < kPerThread; ++i) {
                    logger.Append(line.data(), line.size());
                }
            });
        }
        for (auto &th : workers) th.join();
        auto t1 = std::chrono::steady_clock::now();
        logger.Stop();  // 等待后台全部刷盘完成
        auto t2 = std::chrono::steady_clock::now();
        CHECK(logger.DroppedBuffers() == 0);
        async_frontend_sec = std::chrono::duration<double>(t1 - t0).count();
        async_total_sec = std::chrono::duration<double>(t2 - t0).count();
    }
    CHECK(CountFileLines(async_path) == kTotal);
    unlink(async_path.c_str());

    double total_mb = static_cast<double>(kTotal * line.size()) / (1024.0 * 1024.0);
    printf("[LogBench] Sync  (fwrite+fflush): elapsed=%.3fs  rate=%.0f lines/s  %.1f MB/s\n",
           sync_sec, static_cast<double>(kTotal) / sync_sec, total_mb / sync_sec);
    printf("[LogBench] Async (frontend only): elapsed=%.3fs  rate=%.0f lines/s  %.1f MB/s\n",
           async_frontend_sec, static_cast<double>(kTotal) / async_frontend_sec,
           total_mb / async_frontend_sec);
    printf("[LogBench] Async (with full flush): elapsed=%.3fs  speedup=%.1fx\n", async_total_sec,
           sync_sec / async_frontend_sec);
}

}  // namespace

int main() {
    TestAsyncLoggerCorrectness();
    BenchmarkSyncVsAsync();
    printf("ALL ASYNC LOGGER TESTS PASSED!\n");
    return 0;
}
