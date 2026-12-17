#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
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

void TestMetricsAndGracefulDrain() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    int fd_before = CountOpenFds();
    {
        const int kPort = 18915;
        pulsenet::TcpServer server(kPort);
        server.SetThreadCount(2);

        // 模拟一条耗时 150ms 才回包并关闭的在途业务请求
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            std::string req = buf->ReadAsStringAndPop(buf->ReadableSize());
            conn->GetLoop()->RunAfterMs(150, [conn, req]() {
                conn->Send("reply:" + req);
                conn->Shutdown();
            });
        });

        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        // 1. 建立连接并发送在途请求
        pulsenet::Socket cli;
        CHECK(cli.CreateClient(kPort, "127.0.0.1"));
        const std::string payload = "in-flight-job";
        CHECK(cli.Send(payload.data(), payload.size()) == static_cast<ssize_t>(payload.size()));

        // 等待服务端收到请求后，立刻发起优雅排干停机（宽限 2000ms）
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        auto snap_mid = server.SnapshotMetrics();
        CHECK(snap_mid.active_connections == 1);
        CHECK(snap_mid.total_connections == 1);
        CHECK(snap_mid.bytes_read == payload.size());
        CHECK(snap_mid.messages_received == 1);

        auto drain_start = std::chrono::steady_clock::now();
        server.GracefulShutdown(2000);

        // 2. 排干期间新连接应该被立即拒绝
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pulsenet::Socket rejected_cli;
        CHECK(!rejected_cli.CreateClient(kPort, "127.0.0.1"));

        // 3. 原有连接上的在途请求必须完整收到响应
        char resp_buf[64] = {0};
        const std::string expected = "reply:" + payload;
        size_t got = 0;
        while (got < expected.size()) {
            ssize_t n = cli.Recv(resp_buf + got, expected.size() - got);
            CHECK(n > 0);
            got += static_cast<size_t>(n);
        }
        CHECK(std::string(resp_buf, got) == expected);
        cli.Close();

        // 4. 服务端应在所有在途连接排干后迅速退出（远早于 2000ms 兜底超时）
        srv_thread.join();
        auto drain_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - drain_start)
                            .count();
        printf("[TestGracefulDrain] in-flight reply received, drained in %lld ms\n",
               static_cast<long long>(drain_ms));
        CHECK(drain_ms < 1000);

        // 5. 校验最终指标与 Prometheus 文本导出
        auto snap_end = server.SnapshotMetrics();
        CHECK(snap_end.active_connections == 0);
        CHECK(snap_end.total_connections == 1);
        CHECK(snap_end.bytes_read == payload.size());
        CHECK(snap_end.bytes_written == expected.size());

        std::string prom = server.ExportPrometheusMetrics();
        CHECK(prom.find("pulsenet_active_connections 0") != std::string::npos);
        CHECK(prom.find("pulsenet_connections_total 1") != std::string::npos);
        CHECK(prom.find("pulsenet_bytes_written_total " + std::to_string(expected.size())) !=
              std::string::npos);
        printf("[TestMetrics] Prometheus export:\n%s", prom.c_str());
    }
    int fd_after = CountOpenFds();
    printf("[TestMetricsAndDrain] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

}  // namespace

int main() {
    TestMetricsAndGracefulDrain();
    printf("ALL METRICS & GRACEFUL DRAIN TESTS PASSED!\n");
    return 0;
}
