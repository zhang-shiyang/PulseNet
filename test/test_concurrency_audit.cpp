#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <iostream>
#include <thread>
#include <vector>

#include "pulsenet/net/Server.h"
#include "../examples/http/http.hpp"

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

// 5. 验证 Release 下 Any::get 判空/类型不匹配安全、Buffer 自追加无 UAF 且不发生下溢
static void TestAnyAndBufferSafety() {
    pulsenet::Any empty_any;
    CHECK(empty_any.get<int>() == nullptr);
    pulsenet::Any int_any(123);
    CHECK(int_any.get<std::string>() == nullptr);
    CHECK(int_any.get<int>() != nullptr && *int_any.get<int>() == 123);

    pulsenet::Buffer buf;
    std::string chunk(1500, 'A');
    buf.WriteStringAndPush(chunk);
    // 自追加会触发扩容，验证不会发生悬空指针 UAF
    buf.WriteBufferAndPush(buf);
    CHECK(buf.ReadableSize() == 3000);
    std::string out = buf.ReadAsStringAndPop(3000);
    CHECK(out.size() == 3000 && out[0] == 'A' && out[2999] == 'A');
    CHECK(buf.ReadableSize() == 0);
    std::cout << "[TestAnyAndBufferSafety] PASSED" << std::endl;
}

// 6. 验证单线程 TcpServer 带活跃连接停服析构时 ReleaseInLoop 能正常执行（active_connections 归零且触发回调）
static void TestSingleThreadServerActiveTeardown() {
    int fd_before = CountOpenFds();
    std::atomic<int> closed_hits(0);
    {
        pulsenet::TcpServer server(19204);
        server.SetThreadCount(0);
        server.SetClosedCallback([&closed_hits](const pulsenet::ConnectionPtr & /*conn*/) {
            closed_hits.fetch_add(1);
        });
        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        pulsenet::Socket cli;
        CHECK(cli.CreateClient(19204, "127.0.0.1"));
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        CHECK(server.SnapshotMetrics().active_connections == 1);

        server.Stop();
        srv_thread.join();
        cli.Close();
    }
    CHECK(closed_hits.load() == 1);
    int fd_after = CountOpenFds();
    std::cout << "[TestSingleThreadServerActiveTeardown] closed_hits=" << closed_hits.load()
              << " fd_before=" << fd_before << " fd_after=" << fd_after << std::endl;
    CHECK(fd_before == fd_after);
}

// 7. 验证 HTTP 示例安全加固：目录穿越 /./../ 拦截、非法/负 Content-Length 不崩溃、空路径拦截、UTF-8 编码正确
static void TestHttpSecurityHardening() {
    CHECK(!Util::ValidPath("/./../etc/passwd"));
    CHECK(!Util::ValidPath("/././../../etc/passwd"));
    CHECK(!Util::ValidPath("/../secret"));
    CHECK(!Util::ValidPath(""));
    CHECK(Util::ValidPath("/index.html"));
    CHECK(Util::ValidPath("/a/./b/../c.txt"));

    // 非法 Content-Length 不抛异常，返回 400
    {
        HttpContext ctx;
        pulsenet::Buffer buf;
        buf.WriteStringAndPush("POST /login HTTP/1.1\r\nContent-Length: abc\r\n\r\n");
        ctx.RecvHttpRequest(&buf);
        CHECK(ctx.RespStatus() == 400);
    }
    // 负数 Content-Length 返回 400
    {
        HttpContext ctx;
        pulsenet::Buffer buf;
        buf.WriteStringAndPush("POST /login HTTP/1.1\r\ncontent-length: -10\r\n\r\n");
        ctx.RecvHttpRequest(&buf);
        CHECK(ctx.RespStatus() == 400);
    }
    // 超大 Content-Length 返回 413
    {
        HttpContext ctx;
        pulsenet::Buffer buf;
        buf.WriteStringAndPush("POST /login HTTP/1.1\r\nContent-Length: 999999999\r\n\r\n");
        ctx.RecvHttpRequest(&buf);
        CHECK(ctx.RespStatus() == 413);
    }
    // 空路径与目录穿越在请求行解析阶段即拦截返回 400
    {
        HttpContext ctx;
        pulsenet::Buffer buf;
        buf.WriteStringAndPush("GET ?a=1 HTTP/1.1\r\n\r\n");
        ctx.RecvHttpRequest(&buf);
        CHECK(ctx.RespStatus() == 400);
    }
    {
        HttpContext ctx;
        pulsenet::Buffer buf;
        buf.WriteStringAndPush("GET /./../etc/passwd HTTP/1.1\r\n\r\n");
        ctx.RecvHttpRequest(&buf);
        CHECK(ctx.RespStatus() == 400);
    }
    // UTF-8 字节编码无符号扩展 BUG（"中" = 0xE4 0xB8 0xAD）
    std::string encoded = Util::UrlEncode("\xE4\xB8\xAD", false);
    CHECK(encoded == "%E4%B8%AD");
    CHECK(Util::UrlDecode("%E4%B8%AD", false) == "\xE4\xB8\xAD");
    std::cout << "[TestHttpSecurityHardening] PASSED" << std::endl;
}

int main() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    TestSocketReusePortOptIn();
    TestTimerWheelCancelAndReadd();
    TestTcpClientCrossThreadTeardown();
    TestAsyncLoggerConcurrentDisable();
    TestAnyAndBufferSafety();
    TestSingleThreadServerActiveTeardown();
    TestHttpSecurityHardening();
    std::cout << "ALL CONCURRENCY AUDIT REGRESSION TESTS PASSED!" << std::endl;
    return 0;
}
