#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "pulsenet/net/Server.h"

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            abort();                                                                        \
        }                                                                                   \
    } while (0)

namespace {

void TestBufferInt32AndReset() {
    pulsenet::Buffer buf;
    int32_t v1 = static_cast<int32_t>(htonl(123456));
    int32_t v2 = static_cast<int32_t>(htonl(7890));
    buf.WriteAndPush(&v1, sizeof(v1));
    buf.WriteAndPush(&v2, sizeof(v2));

    CHECK(buf.ReadableSize() == 8);
    CHECK(buf.PeekInt32() == 123456);
    CHECK(buf.ReadableSize() == 8);
    CHECK(buf.ReadInt32() == 123456);
    CHECK(buf.ReadableSize() == 4);
    CHECK(buf.PeekInt32() == 7890);
    buf.RetrieveInt32();
    CHECK(buf.ReadableSize() == 0);
    CHECK(buf.HeadIdleSize() == 0);
    printf("[TestBufferInt32] PASSED\n");
}

void TestLogLevelControl() {
    CHECK(pulsenet::GetLogLevel() == pulsenet::LogLevel::kInfo);
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    CHECK(pulsenet::GetLogLevel() == pulsenet::LogLevel::kError);
    pulsenet::SetLogLevel(pulsenet::LogLevel::kInfo);
    printf("[TestLogLevel] PASSED\n");
}

void RunPingPongBenchmark() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);

    const int kPort = 18904;
    const int kServerThreads = 4;
    const int kClientThreads = 8;
    const int kRequestsPerClient = 5000;  // 总计 40,000 次完整 TCP RTT 请求响应
    const std::string kPayload(64, 'A');

    pulsenet::TcpServer server(kPort);
    server.SetThreadCount(kServerThreads);
    server.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
        conn->SetTcpNoDelay(true);
    });
    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
    });

    std::thread srv_thread([&server]() { server.Start(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::vector<std::vector<double>> all_latencies(kClientThreads);
    std::vector<std::thread> clients;
    clients.reserve(kClientThreads);

    auto bench_start = std::chrono::steady_clock::now();
    for (int t = 0; t < kClientThreads; ++t) {
        clients.emplace_back([&, t]() {
            pulsenet::Socket cli;
            CHECK(cli.CreateClient(kPort, "127.0.0.1"));
            cli.SetTcpNoDelay(true);

            auto &lats = all_latencies[t];
            lats.reserve(kRequestsPerClient);
            std::string recv_buf(kPayload.size(), '\0');

            for (int i = 0; i < kRequestsPerClient; ++i) {
                auto t0 = std::chrono::steady_clock::now();
                ssize_t sent = cli.Send(kPayload.data(), kPayload.size());
                CHECK(sent == static_cast<ssize_t>(kPayload.size()));

                size_t got = 0;
                while (got < kPayload.size()) {
                    ssize_t n = cli.Recv(&recv_buf[got], kPayload.size() - got);
                    CHECK(n > 0);
                    got += static_cast<size_t>(n);
                }
                CHECK(recv_buf == kPayload);
                auto t1 = std::chrono::steady_clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
                lats.push_back(us);
            }
            cli.Close();
        });
    }

    for (auto &th : clients) th.join();
    auto bench_end = std::chrono::steady_clock::now();

    server.Stop();
    srv_thread.join();

    std::vector<double> merged;
    merged.reserve(kClientThreads * kRequestsPerClient);
    double sum_us = 0.0;
    for (const auto &v : all_latencies) {
        for (double x : v) {
            merged.push_back(x);
            sum_us += x;
        }
    }
    std::sort(merged.begin(), merged.end());

    double total_sec = std::chrono::duration<double>(bench_end - bench_start).count();
    double qps = static_cast<double>(merged.size()) / total_sec;
    double avg_us = sum_us / static_cast<double>(merged.size());
    double p50_us = merged[merged.size() * 50 / 100];
    double p99_us = merged[merged.size() * 99 / 100];

    printf("[Benchmark] threads=%d clients=%d total_reqs=%zu payload=%zuB\n",
           kServerThreads, kClientThreads, merged.size(), kPayload.size());
    printf("[Benchmark] elapsed=%.3fs  QPS=%.0f req/s  avg=%.1fus  P50=%.1fus  P99=%.1fus\n",
           total_sec, qps, avg_us, p50_us, p99_us);
}

}  // namespace

int main() {
    TestBufferInt32AndReset();
    TestLogLevelControl();
    RunPingPongBenchmark();
    printf("ALL STAGE 4 TESTS PASSED!\n");
    return 0;
}
