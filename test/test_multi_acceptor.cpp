#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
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

void TestMultiAcceptorCorrectnessAndFdLeak() {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kError);
    int fd_before = CountOpenFds();
    {
        const int kPort = 18920;
        pulsenet::TcpServer server(kPort);
        server.SetThreadCount(4);
        server.EnableMultiAcceptor(true);
        server.EnableCpuAffinity(true);
        server.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
            conn->SetTcpNoDelay(true);
        });
        server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
            conn->Send(buf->ReadPosition(), buf->ReadableSize());
            buf->MoveReadOffset(buf->ReadableSize());
        });

        std::thread srv_thread([&server]() { server.Start(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        const int kClients = 16;
        std::vector<std::thread> clients;
        for (int i = 0; i < kClients; ++i) {
            clients.emplace_back([kPort, i]() {
                pulsenet::Socket cli;
                CHECK(cli.CreateClient(kPort, "127.0.0.1"));
                std::string msg = "multi-acceptor-msg-" + std::to_string(i);
                CHECK(cli.Send(msg.data(), msg.size()) == static_cast<ssize_t>(msg.size()));
                char buf[64] = {0};
                ssize_t n = cli.Recv(buf, sizeof(buf) - 1);
                CHECK(n == static_cast<ssize_t>(msg.size()));
                CHECK(std::string(buf, static_cast<size_t>(n)) == msg);
                cli.Close();
            });
        }
        for (auto &th : clients) th.join();

        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        auto snap = server.SnapshotMetrics();
        printf("[TestMultiAcceptor] total_conns=%llu active=%llu bytes_read=%llu\n",
               static_cast<unsigned long long>(snap.total_connections),
               static_cast<unsigned long long>(snap.active_connections),
               static_cast<unsigned long long>(snap.bytes_read));
        CHECK(snap.total_connections == kClients);

        server.GracefulShutdown(2000);
        srv_thread.join();
    }
    int fd_after = CountOpenFds();
    printf("[TestMultiAcceptor] fd_before=%d fd_after=%d\n", fd_before, fd_after);
    CHECK(fd_before == fd_after);
}

double RunShortConnBench(int port, bool multi_acceptor, bool cpu_affinity) {
    pulsenet::SetLogLevel(pulsenet::LogLevel::kOff);

    const int kServerThreads = 4;
    const int kClientThreads = 16;
    const int kDurationSec = 2;
    const std::string kPayload(64, 'S');

    pulsenet::TcpServer server(port);
    server.SetThreadCount(kServerThreads);
    server.EnableMultiAcceptor(multi_acceptor);
    server.EnableCpuAffinity(cpu_affinity);
    server.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
        conn->SetTcpNoDelay(true);
    });
    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
        conn->Shutdown();
    });

    std::thread srv_thread([&server]() { server.Start(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::atomic<bool> stop_flag(false);
    std::atomic<uint64_t> total_conns(0);
    std::vector<std::thread> clients;
    clients.reserve(kClientThreads);

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kClientThreads; ++i) {
        clients.emplace_back([&]() {
            char buf[64];
            uint64_t local_cnt = 0;
            while (!stop_flag.load(std::memory_order_relaxed)) {
                pulsenet::Socket cli;
                if (!cli.CreateClient(static_cast<uint16_t>(port), "127.0.0.1")) {
                    continue;
                }
                cli.SetTcpNoDelay(true);
                if (cli.Send(kPayload.data(), kPayload.size()) !=
                    static_cast<ssize_t>(kPayload.size())) {
                    cli.Close();
                    continue;
                }
                size_t got = 0;
                bool ok = true;
                while (got < kPayload.size()) {
                    ssize_t n = cli.Recv(buf + got, kPayload.size() - got);
                    if (n <= 0) {
                        ok = false;
                        break;
                    }
                    got += static_cast<size_t>(n);
                }
                cli.Close();
                if (ok) local_cnt++;
            }
            total_conns.fetch_add(local_cnt, std::memory_order_relaxed);
        });
    }

    std::this_thread::sleep_for(std::chrono::seconds(kDurationSec));
    stop_flag.store(true, std::memory_order_relaxed);
    for (auto &th : clients) th.join();
    auto t1 = std::chrono::steady_clock::now();

    server.Stop();
    srv_thread.join();

    double elapsed = std::chrono::duration<double>(t1 - t0).count();
    double cps = static_cast<double>(total_conns.load()) / elapsed;
    printf("[CPS Bench] mode=%-28s conns=%llu elapsed=%.2fs CPS=%.0f conn/s\n",
           multi_acceptor ? "SO_REUSEPORT+Affinity" : "Main-Sub SingleAcceptor",
           static_cast<unsigned long long>(total_conns.load()), elapsed, cps);
    return cps;
}

}  // namespace

int main() {
    TestMultiAcceptorCorrectnessAndFdLeak();
    RunShortConnBench(18921, false, false);
    RunShortConnBench(18922, true, true);
    printf("ALL MULTI-ACCEPTOR TESTS PASSED!\n");
    return 0;
}
