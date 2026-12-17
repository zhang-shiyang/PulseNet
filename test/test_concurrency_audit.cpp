#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <iostream>
#include <thread>
#include <vector>

#include "pulsenet/net/Server.h"

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__    \
                      << std::endl;                                                      \
            std::abort();                                                                \
        }                                                                                \
    } while (0)

static int CountOpenFds() {
    DIR *dir = opendir("/proc/self/fd");
    CHECK(dir != nullptr);
    int count = 0;
    while (struct dirent *entry = readdir(dir)) {
        if (entry->d_name[0] != '.') {
            ++count;
        }
    }
    closedir(dir);
    return count - 1;
}

// 1. 验证默认单 Acceptor 模式下不开启 SO_REUSEPORT，防止同端口误启双进程静默抢流
static void TestSocketReusePortOptIn() {
    int fd_before = CountOpenFds();
    {
        pulsenet::Socket s1;
        CHECK(s1.CreateServer(19201, "127.0.0.1", true, false));

        pulsenet::Socket s2;
        CHECK(!s2.CreateServer(19201, "127.0.0.1", true, false));
        CHECK(s2.Fd() == -1);  // 绑定失败后必须立即关闭 fd，不泄漏

        pulsenet::Socket r1;
        pulsenet::Socket r2;
        CHECK(r1.CreateServer(19202, "127.0.0.1", true, true));
        CHECK(r2.CreateServer(19202, "127.0.0.1", true, true));
    }
    int fd_after = CountOpenFds();
    std::cout << "[TestSocketReusePortOptIn] fd_before=" << fd_before << " fd_after=" << fd_after
              << std::endl;
    CHECK(fd_before == fd_after);
}

// 2. 验证 TimerWheel 取消后立即同 ID 重建定时任务能够正常触发，且旧任务滑落不误删新任务
static void TestTimerWheelCancelAndReadd() {
    int fd_before = CountOpenFds();
    {
        pulsenet::LoopThread lt;
        pulsenet::EventLoop *loop = lt.GetLoop();

        std::atomic<int> old_fired(0);
        std::atomic<int> new_fired(0);

        loop->RunInLoop([loop, &old_fired, &new_fired]() {
            loop->TimerAdd(42, 2, [&old_fired]() { old_fired.fetch_add(1); });
            CHECK(loop->HasTimer(42));
            loop->TimerCancel(42);
            CHECK(!loop->HasTimer(42));
            loop->TimerAdd(42, 1, [&new_fired]() { new_fired.fetch_add(1); });
            CHECK(loop->HasTimer(42));
        });

        for (int i = 0; i < 40 && new_fired.load() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(old_fired.load() == 0);
        CHECK(new_fired.load() == 1);
    }
    int fd_after = CountOpenFds();
    std::cout << "[TestTimerWheelCancelAndReadd] fd_before=" << fd_before
              << " fd_after=" << fd_after << std::endl;
    CHECK(fd_before == fd_after);
}

// 3. 验证 TcpClient 跨线程析构与对端同时断连并发时无 UAF、无死锁、零 fd 泄漏
static void TestTcpClientCrossThreadTeardown() {
    int fd_before = CountOpenFds();
    {
        pulsenet::TcpServer server(19203);
        server.SetThreadCount(2);
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            std::string msg = buf->ReadAsStringAndPop(buf->ReadableSize());
            conn->Send(msg);
        });
        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        pulsenet::LoopThread client_lt;
        for (int round = 0; round < 10; ++round) {
            std::atomic<bool> connected(false);
            {
                pulsenet::TcpClient client(client_lt.GetLoop(), "127.0.0.1", 19203);
                client.SetConnectedCallback([&connected](const pulsenet::ConnectionPtr &conn) {
                    connected.store(true);
                    conn->Send("ping");
                });
                client.Connect();
                for (int i = 0; i < 100 && !connected.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                CHECK(connected.load());
                // 刻意在主线程直接离开作用域析构 TcpClient（连接仍处于活跃通信态）
            }
        }

        server.Stop();
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    std::cout << "[TestTcpClientCrossThreadTeardown] fd_before=" << fd_before
              << " fd_after=" << fd_after << std::endl;
    CHECK(fd_before == fd_after);
}

// 4. 验证多线程高频写日志同时动态开关/切换 AsyncLogger 无 UAF 崩溃
static void TestAsyncLoggerConcurrentDisable() {
    const std::string log_path1 = "/tmp/pulsenet_audit_log1.log";
    const std::string log_path2 = "/tmp/pulsenet_audit_log2.log";
    std::remove(log_path1.c_str());
    std::remove(log_path2.c_str());

    pulsenet::SetLogLevel(pulsenet::LogLevel::kInfo);
    // 关闭异步日志后的降级输出重定向到空回调，避免测试刷屏 stdout
    pulsenet::SetLogOutput([](const char *, size_t) {});
    pulsenet::EnableAsyncLogging(log_path1, 1);

    std::atomic<bool> stop_writers(false);
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([t, &stop_writers]() {
            int seq = 0;
            while (!stop_writers.load(std::memory_order_relaxed)) {
                PULSENET_INF_LOG("audit writer=%d seq=%d", t, seq++);
            }
        });
    }

    for (int i = 0; i < 5; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pulsenet::EnableAsyncLogging((i % 2 == 0) ? log_path2 : log_path1, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pulsenet::DisableAsyncLogging();
    }

    stop_writers.store(true, std::memory_order_relaxed);
    for (auto &th : writers) {
        th.join();
    }
    pulsenet::DisableAsyncLogging();
    pulsenet::SetLogOutput(nullptr);
    std::remove(log_path1.c_str());
    std::remove(log_path2.c_str());
    std::cout << "[TestAsyncLoggerConcurrentDisable] PASSED" << std::endl;
}

int main() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    TestSocketReusePortOptIn();
    TestTimerWheelCancelAndReadd();
    TestTcpClientCrossThreadTeardown();
    TestAsyncLoggerConcurrentDisable();
    std::cout << "ALL CONCURRENCY AUDIT REGRESSION TESTS PASSED!" << std::endl;
    return 0;
}
