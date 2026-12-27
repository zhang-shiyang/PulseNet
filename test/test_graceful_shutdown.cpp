#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <string>
#include <thread>
#include <unistd.h>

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

void TestLoopThreadLifecycleAndFdLeak() {
    int fd_before = CountOpenFds();
    for (int i = 0; i < 20; ++i) {
        pulsenet::LoopThread lt;
        pulsenet::EventLoop *loop = lt.GetLoop();
        CHECK(loop != nullptr);

        bool ran = false;
        std::mutex mtx;
        std::condition_variable cv;
        loop->RunInLoop([&]() {
            {
                std::unique_lock<std::mutex> lock(mtx);
                ran = true;
                cv.notify_one();
            }
        });
        {
            std::unique_lock<std::mutex> lock(mtx);
            cv.wait(lock, [&]() { return ran; });
        }
        // 离开作用域自动 Stop() + join() + 关闭 epfd/eventfd/timerfd
    }
    int fd_after = CountOpenFds();
    printf("[TestLoopThread] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

void TestTcpServerGracefulShutdown() {
    int fd_before = CountOpenFds();
    {
        pulsenet::TcpServer server(18901);
        server.SetThreadCount(2);
        server.EnableInactiveRelease(10);
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            std::string data = buf->ReadAsStringAndPop(buf->ReadableSize());
            conn->Send(data.data(), data.size());
        });

        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        // 发起一次真实 TCP 收发
        pulsenet::Socket cli;
        CHECK(cli.CreateClient(18901, "127.0.0.1"));
        const std::string msg = "graceful-shutdown-test";
        CHECK(cli.Send(msg.data(), msg.size()) == static_cast<ssize_t>(msg.size()));
        char buf[64] = {0};
        ssize_t n = cli.Recv(buf, sizeof(buf) - 1);
        CHECK(n == static_cast<ssize_t>(msg.size()));
        CHECK(std::string(buf, static_cast<size_t>(n)) == msg);
        cli.Close();

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        server.Stop();
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    printf("[TestTcpServer] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

}  // namespace

int main() {
    TestLoopThreadLifecycleAndFdLeak();
    TestTcpServerGracefulShutdown();
    printf("ALL GRACEFUL SHUTDOWN TESTS PASSED!\n");
    return 0;
}
