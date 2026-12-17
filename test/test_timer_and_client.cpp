#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <mutex>
#include <string>
#include <thread>

#include "pulsenet/net/Server.h"

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            abort();                                                                        \
        }                                                                                   \
    } while (0)

namespace {

int CountOpenFds() {
    DIR *dir = opendir("/proc/self/fd");
    CHECK(dir != nullptr);
    int count = 0;
    while (struct dirent *ent = readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        count++;
    }
    closedir(dir);
    return count;
}

void TestTimerQueue() {
    int fd_before = CountOpenFds();
    {
        pulsenet::LoopThread lt;
        pulsenet::EventLoop *loop = lt.GetLoop();

        // 1. 一次性毫秒定时（80ms）
        std::mutex mtx;
        std::condition_variable cv;
        bool once_fired = false;
        auto start = std::chrono::steady_clock::now();
        loop->RunAfterMs(80, [&]() {
            {
                std::unique_lock<std::mutex> lock(mtx);
                once_fired = true;
            }
            cv.notify_one();
        });

        // 2. 取消定时器（50ms，立即取消）
        std::atomic<bool> canceled_fired(false);
        uint64_t cancel_id = loop->RunAfterMs(50, [&]() { canceled_fired.store(true); });
        loop->CancelTimer(cancel_id);

        // 3. 周期定时器（40ms），在第 3 次回调内部自取消
        std::atomic<int> repeat_count(0);
        std::atomic<uint64_t> repeat_id(0);
        uint64_t id = loop->RunEveryMs(40, [&]() {
            int c = repeat_count.fetch_add(1) + 1;
            if (c >= 3) {
                loop->CancelTimer(repeat_id.load());
            }
        });
        repeat_id.store(id);

        {
            std::unique_lock<std::mutex> lock(mtx);
            bool ok = cv.wait_for(lock, std::chrono::milliseconds(500), [&]() { return once_fired; });
            CHECK(ok);
        }
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();
        printf("[TestTimerQueue] once_fired elapsed=%lld ms\n", static_cast<long long>(elapsed_ms));
        CHECK(elapsed_ms >= 60 && elapsed_ms < 400);

        // 等待足够时间，确认被取消的定时器和自取消的周期定时器不再触发
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        CHECK(!canceled_fired.load());
        printf("[TestTimerQueue] repeat_count=%d (expected 3)\n", repeat_count.load());
        CHECK(repeat_count.load() == 3);
    }
    int fd_after = CountOpenFds();
    printf("[TestTimerQueue] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

void TestTcpClientConnectAndEcho() {
    int fd_before = CountOpenFds();
    {
        pulsenet::TcpServer server(18902);
        server.SetThreadCount(2);
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            std::string data = buf->ReadAsStringAndPop(buf->ReadableSize());
            conn->Send(data.data(), data.size());
        });
        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        {
            pulsenet::LoopThread cli_thread;
            pulsenet::TcpClient client(cli_thread.GetLoop(), "127.0.0.1", 18902);

            std::mutex mtx;
            std::condition_variable cv;
            std::string received;

            client.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
                const std::string msg = "hello-from-tcpclient";
                conn->Send(msg.data(), msg.size());
            });
            client.SetMessageCallback([&](const pulsenet::ConnectionPtr & /*conn*/,
                                          pulsenet::Buffer *buf) {
                std::string data = buf->ReadAsStringAndPop(buf->ReadableSize());
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    received += data;
                }
                cv.notify_one();
            });

            client.Connect();

            {
                std::unique_lock<std::mutex> lock(mtx);
                bool ok = cv.wait_for(lock, std::chrono::seconds(2),
                                      [&]() { return received == "hello-from-tcpclient"; });
                CHECK(ok);
            }
            printf("[TestTcpClientEcho] received=[%s]\n", received.c_str());
            client.Disconnect();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        server.Stop();
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    printf("[TestTcpClientEcho] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

void TestTcpClientRetryBeforeServerStarts() {
    int fd_before = CountOpenFds();
    {
        pulsenet::LoopThread cli_thread;
        pulsenet::TcpClient client(cli_thread.GetLoop(), "127.0.0.1", 18903);
        client.EnableRetry();
        client.SetInitRetryDelayMs(50);

        std::mutex mtx;
        std::condition_variable cv;
        std::string received;

        client.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
            const std::string msg = "retry-ok";
            conn->Send(msg.data(), msg.size());
        });
        client.SetMessageCallback(
            [&](const pulsenet::ConnectionPtr & /*conn*/, pulsenet::Buffer *buf) {
                std::string data = buf->ReadAsStringAndPop(buf->ReadableSize());
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    received += data;
                }
                cv.notify_one();
            });

        // 服务端尚未启动时先发起连接，触发 Connector 退避重试
        client.Connect();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));

        // 延迟启动服务端
        pulsenet::TcpServer server(18903);
        server.SetThreadCount(1);
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            std::string data = buf->ReadAsStringAndPop(buf->ReadableSize());
            conn->Send(data.data(), data.size());
        });
        std::thread srv_thread([&server]() { server.Start(); });

        {
            std::unique_lock<std::mutex> lock(mtx);
            bool ok = cv.wait_for(lock, std::chrono::seconds(3),
                                  [&]() { return received == "retry-ok"; });
            CHECK(ok);
        }
        printf("[TestTcpClientRetry] received=[%s]\n", received.c_str());

        client.Disconnect();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        server.Stop();
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    printf("[TestTcpClientRetry] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

}  // namespace

int main() {
    TestTimerQueue();
    TestTcpClientConnectAndEcho();
    TestTcpClientRetryBeforeServerStarts();
    printf("ALL TIMER & TCPCLIENT TESTS PASSED!\n");
    return 0;
}
