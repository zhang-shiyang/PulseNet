#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <mutex>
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

// 1. 测试 Buffer::ReadFd 分散读：写入超过初始 1024B 的大包，验证 readv 借用 extrabuf 完整读入
void TestBufferReadFdScattered() {
    int pipefds[2];
    CHECK(pipe(pipefds) == 0);

    const std::string payload(8192, 'M');
    ssize_t wrote = write(pipefds[1], payload.data(), payload.size());
    CHECK(wrote == static_cast<ssize_t>(payload.size()));

    pulsenet::Buffer buf;
    int saved_errno = 0;
    ssize_t n = buf.ReadFd(pipefds[0], &saved_errno);
    CHECK(n == static_cast<ssize_t>(payload.size()));
    CHECK(buf.ReadableSize() == payload.size());
    CHECK(buf.ReadAsStringAndPop(buf.ReadableSize()) == payload);

    close(pipefds[0]);
    close(pipefds[1]);
    printf("[TestBufferReadFd] 8KB scattered readv PASSED\n");
}

// 2. 测试 HighWaterMark 背压回调 + WriteComplete 回调 + Acceptor::_idle_fd 零泄漏
void TestBackpressureAndWriteComplete() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    int fd_before = CountOpenFds();
    {
        const int kPort = 18910;
        const size_t kLargeSize = 4 * 1024 * 1024;  // 4MB，足够撑满内核发送缓冲触发高水位
        const size_t kHighWater = 64 * 1024;        // 64KB 高水位阈值

        std::atomic<int> hwm_hits(0);
        std::atomic<size_t> hwm_bytes(0);
        std::atomic<int> write_complete_hits(0);
        std::mutex mtx;
        std::condition_variable cv;

        pulsenet::TcpServer server(kPort);
        server.SetThreadCount(1);
        server.SetHighWaterMarkCallback(
            [&](const pulsenet::ConnectionPtr & /*conn*/, size_t bytes) {
                hwm_hits.fetch_add(1);
                hwm_bytes.store(bytes);
                cv.notify_all();
            },
            kHighWater);
        server.SetWriteCompleteCallback([&](const pulsenet::ConnectionPtr & /*conn*/) {
            write_complete_hits.fetch_add(1);
            cv.notify_all();
        });
        server.SetConnectedCallback([&](const pulsenet::ConnectionPtr &conn) {
            std::string big_data(kLargeSize, 'Z');
            conn->Send(big_data);
        });

        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        // 客户端连上后先不读，等待服务端发送缓冲区积压触发 HighWaterMarkCallback
        pulsenet::Socket cli;
        CHECK(cli.CreateClient(kPort, "127.0.0.1"));

        {
            std::unique_lock<std::mutex> lock(mtx);
            bool ok = cv.wait_for(lock, std::chrono::seconds(2),
                                  [&]() { return hwm_hits.load() > 0; });
            CHECK(ok);
        }
        printf("[TestBackpressure] HighWaterMark triggered: hits=%d queued_bytes=%zu\n",
               hwm_hits.load(), hwm_bytes.load());
        CHECK(hwm_hits.load() == 1);
        CHECK(hwm_bytes.load() >= kHighWater);

        // 客户端开始把 4MB 全部读完，验证服务端触发 WriteCompleteCallback
        size_t total_read = 0;
        char chunk[65536];
        while (total_read < kLargeSize) {
            ssize_t n = cli.Recv(chunk, sizeof(chunk));
            CHECK(n > 0);
            total_read += static_cast<size_t>(n);
        }
        {
            std::unique_lock<std::mutex> lock(mtx);
            bool ok = cv.wait_for(lock, std::chrono::seconds(2),
                                  [&]() { return write_complete_hits.load() > 0; });
            CHECK(ok);
        }
        printf("[TestBackpressure] WriteComplete triggered: hits=%d total_read=%zu\n",
               write_complete_hits.load(), total_read);

        cli.Close();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        server.Stop();
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    printf("[TestBackpressure] fd_before=%d fd_after=%d (idle_fd cleaned)\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

}  // namespace

int main() {
    TestBufferReadFdScattered();
    TestBackpressureAndWriteComplete();
    printf("ALL MUDUO FEATURE TESTS PASSED!\n");
    return 0;
}
