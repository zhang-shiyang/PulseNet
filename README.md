> **English** | [简体中文](README.zh-CN.md)

# PulseNet

[![PulseNet CI](https://github.com/zhang-shiyang/PulseNet/actions/workflows/ci.yml/badge.svg)](https://github.com/zhang-shiyang/PulseNet/actions/workflows/ci.yml)
![C++11](https://img.shields.io/badge/C++-11-00599C?style=flat-square&logo=cplusplus&logoColor=white)
![Platform](https://img.shields.io/badge/Linux-epoll%20%7C%20eventfd%20%7C%20timerfd-FCC624?style=flat-square&logo=linux&logoColor=black)
![Build](https://img.shields.io/badge/CMake-3.10+-064F8C?style=flat-square&logo=cmake&logoColor=white)
![Dependencies](https://img.shields.io/badge/Dependencies-Zero-2EA44F?style=flat-square)
![License](https://img.shields.io/badge/License-MIT-blue?style=flat-square)

**PulseNet** is a zero-dependency **Linux C++11 high-concurrency Reactor network engine** (`namespace pulsenet`) built for high-performance internal services and RPC transport layers.

Built on the classic **One Loop Per Thread** model, PulseNet combines **Muduo**-style stability guarantees, **Seastar / Nginx**-style `SO_REUSEPORT` multi-core sharding with graceful connection draining, and **brpc**-inspired lock-free observability (Prometheus metrics export). All core subsystems are verified by **8 automated test suites (including `/proc/self/fd` zero-leak assertions and concurrency/security audit regressions)** and multi-scenario benchmarks.

> **Deep-Dive Docs (ZH)**: [Architecture & Flow](docs/architecture.md) · [Core Bugfix Postmortem](docs/bugfix-log.md) · [8-Stage Evolution Log](docs/changelog.md) · [Benchmark Report](docs/benchmark.md)

---

## Key Features

- **Dual Accept Modes + CPU Affinity**: Supports classic Main/Sub Reactor by default, plus one-line `EnableMultiAcceptor()` (per-worker `SO_REUSEPORT` listen sockets distributed directly by the Linux kernel to eliminate single-thread `accept` bottlenecks) and `EnableCpuAffinity()` (`pthread_setaffinity_np`).
- **High-Performance I/O Path**:
  - `Buffer::ReadFd` uses **`readv` + a 64KB stack scatter buffer** for zero extra copies on small packets, with built-in big-endian `PeekInt32` / `ReadInt32` helpers for LV/RPC framing.
  - `Connection::Send` implements a **fast send path** (attempts direct `NonBlockSend` when the output buffer is empty to avoid redundant copies and `EPOLLOUT` round-trips) with `TCP_NODELAY`.
- **Production Stability & Backpressure**:
  - `Acceptor` reserves a `/dev/null` idle fd (`_idle_fd`) to gracefully drain and close connections on `EMFILE`, preventing `epoll` level-triggered busy-spin loops.
  - Full `HighWaterMarkCallback` (prevents slow-consumer OOM) and `WriteCompleteCallback` backpressure loop.
  - Strict RAII teardown + `EventLoop::Stop()` + **`GracefulShutdown(drain_timeout_ms)`** (stops accepting new connections and waits for in-flight responses to flush before exit) — verified with **zero `std::terminate` and zero fd leaks**.
- **Dual Timer Engines**: 60-slot second-granularity `TimerWheel` (idle connection reaping) + millisecond-granularity `TimerQueue` (`CLOCK_MONOTONIC` + `timerfd` + `std::set`, safe self-cancellation inside callbacks for RPC timeouts and reconnect backoff).
- **Event-Driven Non-Blocking Client**: `Connector` (`EPOLLOUT` + `SO_ERROR` check + exponential-backoff reconnect) + `TcpClient`, paired with `LoopThread` for upper-layer RPC clients.
- **Built-In Lock-Free Observability**: `alignas(64)` false-sharing-free atomic `Metrics` with native `ExportPrometheusMetrics()` (`examples/http` exposes `GET /metrics` out of the box).
- **4MB Double-Buffered Async Logger**: `AsyncLogger` performs fast memory `memcpy` and O(1) buffer swaps on the frontend, with lock-free batch disk flushes on the background thread, 100MB overload protection, and graceful flush on exit.

---

## Architecture

```mermaid
flowchart TD
    subgraph ServerSide["Server Accept Modes (Switchable)"]
        M1["Mode A: Main/Sub Reactor\nMain EventLoop + Acceptor"]
        M2["Mode B: SO_REUSEPORT Sharding\nPer-Worker Acceptor + CPU Affinity"]
    end

    Client["Event-Driven Client\nTcpClient + Non-Blocking Connector (Exp Backoff)"] --> ServerSide
    ServerSide --> Pool["LoopThreadPool (Worker Threads)"]

    subgraph Worker["Worker Thread (One Loop Per Thread)"]
        Loop["EventLoop\nPoller(epoll) + eventfd"]
        TW["TimerWheel (Idle Reaping)"]
        TQ["TimerQueue (ms Timers)"]
        Conn["Connection\nSocket + Channel + Buffer(readv/FastPath)\nHighWaterMark Backpressure + Any Context"]
        Loop --- TW
        Loop --- TQ
        Loop --- Conn
    end

    Pool --> Worker
    Worker --> Obs["Lock-Free Metrics (alignas(64))\nPrometheus Export"]
    Worker --> Log["AsyncLogger\n4MB Double-Buffered Logger"]
```

---

## Benchmarks

Environment: WSL 2 Ubuntu 22.04 (i7-12650H 16 cores), `g++ 11.4.0` Release (`-O3`), `TCP_NODELAY` enabled, loopback. Full methodology and reproduction commands in [docs/benchmark.md](docs/benchmark.md).

| Scenario | Config | QPS / Throughput | P50 Latency | P99 Latency |
|---|---|---:|---:|---:|
| **Single-Conn Latency** | 4 threads / 1 conn / 64B | 6,083 req/s | **0.14 ms** | **0.45 ms** |
| **Moderate Concurrency** | 4 threads / 16 conns / 64B | **52,905 req/s** | **0.28 ms** | **0.61 ms** |
| **High-Concurrency RTT** | 4 threads / 64 conns / 64B | **92,705 req/s** | 0.62 ms | 1.71 ms |
| **4KB Bidirectional** | 4 threads / 16 conns / 4096B | **211.6 MB/s** (27,090 req/s) | 0.53 ms | 1.51 ms |
| **Pipeline Batching** | 4 threads / 16 conns / 64B × 16 | **786,818 req/s** (96.0 MB/s) | 0.31 ms | **0.66 ms** |
| **Double-Buffer Logger** | 4 threads / 200k × 97B | **10.35M lines/s (957.7 MB/s)** | **8.3x faster** vs sync `fwrite+fflush` | 0 loss across 100k concurrent logs |

---

## Quick Start

### 1. Build & Run All 8 Automated Test Suites

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

./build/test_graceful_shutdown
./build/test_timer_and_client
./build/test_stage4_perf
./build/test_muduo_features
./build/test_metrics_and_drain
./build/test_multi_acceptor
./build/test_async_logger
./build/test_concurrency_audit
```

### 2. Minimal Server Example (Multi-Acceptor + Async Logging)

```cpp
#include "pulsenet/net/Server.h"

int main() {
    pulsenet::EnableAsyncLogging("/tmp/pulsenet.log");
    pulsenet::SetLogLevel(pulsenet::LogLevel::kInfo);

    pulsenet::TcpServer server(8500);
    server.SetThreadCount(4);
    server.EnableMultiAcceptor(true);   // SO_REUSEPORT per-worker sharding
    server.EnableCpuAffinity(true);     // Pin worker threads to CPU cores
    server.EnableInactiveRelease(30);

    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
    });

    server.Start();
}
```

### 3. Event-Driven Client Example

```cpp
#include <chrono>
#include <thread>
#include "pulsenet/net/Server.h"

int main() {
    pulsenet::LoopThread loop_thread;
    pulsenet::TcpClient client(loop_thread.GetLoop(), "127.0.0.1", 8500);
    client.EnableRetry();
    client.SetConnectedCallback([](const pulsenet::ConnectionPtr &conn) {
        conn->SetTcpNoDelay(true);
        conn->Send("hello pulsenet");
    });
    client.SetMessageCallback([](const pulsenet::ConnectionPtr & /*conn*/, pulsenet::Buffer *buf) {
        std::string resp = buf->ReadAsStringAndPop(buf->ReadableSize());
    });
    client.Connect();
    std::this_thread::sleep_for(std::chrono::seconds(1));
}
```

### 4. Built-In Examples & Benchmark Tool

- **Echo Server** (`:8500`): `./build/echo_server`
- **HTTP Server** (`:8085`, with `GET /metrics` Prometheus endpoint):
  ```bash
  cd examples/http && ../../build/http_server
  ```
- **Multi-Scenario Benchmark**:
  ```bash
  # Usage: ./build/bench_pulsenet <threads> <concurrency> <bytes> <seconds> <pipeline>
  ./build/bench_pulsenet 4 64 64 3 1
  ```

---

## Directory Layout

```text
pulsenet/
├── CMakeLists.txt
├── docs/                # Architecture, bugfix postmortem, changelog & benchmark reports
├── include/pulsenet/
│   ├── base/            # Log, AsyncLogger, Buffer, Any, Metrics
│   └── net/             # Socket, Channel, Poller, TimerWheel, TimerQueue, EventLoop,
│                        # LoopThreadPool, Connection, Acceptor, TcpServer, Connector, TcpClient
├── src/                 # Implementations building libpulsenet.a
├── examples/            # echo/ and http/ (with /metrics)
└── test/                # 8 automated test suites and bench_pulsenet
```
