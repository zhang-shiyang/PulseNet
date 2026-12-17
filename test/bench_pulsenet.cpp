#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "pulsenet/net/Server.h"

namespace {

struct BenchConfig {
    int server_threads = 4;
    int clients = 16;
    size_t payload_bytes = 64;
    int duration_sec = 3;
    int pipeline = 1;
    int port = 19001;
};

bool SendAll(pulsenet::Socket &sock, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = sock.Send(data + sent, len - sent);
        if (n < 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool RecvAll(pulsenet::Socket &sock, char *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = sock.Recv(buf + got, len - got);
        if (n < 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

void RunTcpBenchmark(const BenchConfig &cfg) {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kOff);

    pulsenet::TcpServer server(cfg.port);
    server.SetThreadCount(cfg.server_threads);
    server.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
        conn->SetTcpNoDelay(true);
    });
    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
    });

    std::thread srv_thread([&server]() { server.Start(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::atomic<bool> stop_flag(false);
    std::vector<std::vector<double>> per_client_latencies(cfg.clients);
    std::vector<uint64_t> per_client_reqs(cfg.clients, 0);
    std::vector<std::thread> threads;
    threads.reserve(cfg.clients);

    const size_t batch_bytes = cfg.payload_bytes * static_cast<size_t>(cfg.pipeline);
    const std::string send_batch(batch_bytes, 'X');

    auto start_tp = std::chrono::steady_clock::now();
    for (int i = 0; i < cfg.clients; ++i) {
        threads.emplace_back([&, i]() {
            pulsenet::Socket cli;
            if (!cli.CreateClient(static_cast<uint16_t>(cfg.port), "127.0.0.1")) {
                fprintf(stderr, "client %d connect failed\n", i);
                return;
            }
            cli.SetTcpNoDelay(true);

            std::vector<char> recv_buf(batch_bytes);
            auto &lats = per_client_latencies[i];
            lats.reserve(200000);
            uint64_t reqs = 0;

            while (!stop_flag.load(std::memory_order_relaxed)) {
                auto t0 = std::chrono::steady_clock::now();
                if (!SendAll(cli, send_batch.data(), batch_bytes)) break;
                if (!RecvAll(cli, recv_buf.data(), batch_bytes)) break;
                auto t1 = std::chrono::steady_clock::now();
                double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
                lats.push_back(us);
                reqs += static_cast<uint64_t>(cfg.pipeline);
            }
            per_client_reqs[i] = reqs;
            cli.Close();
        });
    }

    std::this_thread::sleep_for(std::chrono::seconds(cfg.duration_sec));
    stop_flag.store(true, std::memory_order_relaxed);
    for (auto &th : threads) th.join();
    auto end_tp = std::chrono::steady_clock::now();

    server.Stop();
    srv_thread.join();

    uint64_t total_reqs = 0;
    std::vector<double> all_lats;
    double sum_us = 0.0;
    for (int i = 0; i < cfg.clients; ++i) {
        total_reqs += per_client_reqs[i];
        for (double x : per_client_latencies[i]) {
            all_lats.push_back(x);
            sum_us += x;
        }
    }
    std::sort(all_lats.begin(), all_lats.end());

    double elapsed = std::chrono::duration<double>(end_tp - start_tp).count();
    double qps = static_cast<double>(total_reqs) / elapsed;
    // 双向吞吐（请求 + 回显）
    double throughput_mbs = (static_cast<double>(total_reqs) * static_cast<double>(cfg.payload_bytes) * 2.0) /
                            (elapsed * 1024.0 * 1024.0);
    double avg_us = all_lats.empty() ? 0.0 : sum_us / static_cast<double>(all_lats.size());
    double p50_us = all_lats.empty() ? 0.0 : all_lats[all_lats.size() * 50 / 100];
    double p95_us = all_lats.empty() ? 0.0 : all_lats[all_lats.size() * 95 / 100];
    double p99_us = all_lats.empty() ? 0.0 : all_lats[all_lats.size() * 99 / 100];

    printf(
        "RESULT threads=%d clients=%d payload=%zuB pipeline=%d duration=%.2fs "
        "total_reqs=%llu QPS=%.0f throughput=%.1fMB/s avg=%.1fus P50=%.1fus P95=%.1fus P99=%.1fus\n",
        cfg.server_threads, cfg.clients, cfg.payload_bytes, cfg.pipeline, elapsed,
        static_cast<unsigned long long>(total_reqs), qps, throughput_mbs, avg_us, p50_us, p95_us,
        p99_us);
}

}  // namespace

int main(int argc, char **argv) {
    BenchConfig cfg;
    if (argc >= 2) cfg.server_threads = std::atoi(argv[1]);
    if (argc >= 3) cfg.clients = std::atoi(argv[2]);
    if (argc >= 4) cfg.payload_bytes = static_cast<size_t>(std::atoll(argv[3]));
    if (argc >= 5) cfg.duration_sec = std::atoi(argv[4]);
    if (argc >= 6) cfg.pipeline = std::atoi(argv[5]);
    if (argc >= 7) cfg.port = std::atoi(argv[6]);

    RunTcpBenchmark(cfg);
    return 0;
}
