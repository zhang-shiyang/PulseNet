> [English](README.md) | **简体中文**

# PulseNet

[![PulseNet CI](https://github.com/zhang-shiyang/PulseNet/actions/workflows/ci.yml/badge.svg)](https://github.com/zhang-shiyang/PulseNet/actions/workflows/ci.yml)
![C++11](https://img.shields.io/badge/C++-11-00599C?style=flat-square&logo=cplusplus&logoColor=white)
![Platform](https://img.shields.io/badge/Linux-epoll%20%7C%20eventfd%20%7C%20timerfd-FCC624?style=flat-square&logo=linux&logoColor=black)
![Build](https://img.shields.io/badge/CMake-3.10+-064F8C?style=flat-square&logo=cmake&logoColor=white)
![Dependencies](https://img.shields.io/badge/Dependencies-Zero-2EA44F?style=flat-square)
![License](https://img.shields.io/badge/License-MIT-blue?style=flat-square)

**PulseNet** 是一个零外部第三方依赖、面向高性能内网服务与 RPC 底座的 **Linux C++11 高并发 Reactor 网络引擎**（`namespace pulsenet`）。

在经典 **One Loop Per Thread** 模型之上，PulseNet 融合了 **Muduo** 的稳定性设计、**Seastar / Nginx** 的 `SO_REUSEPORT` 多核无中心分片与优雅排干停机，以及 **brpc** 的内置无锁可观测性（Prometheus 指标导出），所有核心能力均通过 **8 套自动化测试（含 `/proc/self/fd` 零泄漏断言与并发/安全审计回归）** 与多维度压测验证。

> **深度文档导航**：[架构与流程图](docs/architecture.md) · [核心 Bug 复盘](docs/bugfix-log.md) · [8 阶段演进留痕](docs/changelog.md) · [性能压测报告](docs/benchmark.md)

---

## 核心特性

- **双接入模式 + CPU 亲和性绑核**：默认支持经典主从 Reactor，同时支持一键开启 `EnableMultiAcceptor()`（每工作线程独立 `SO_REUSEPORT` 监听，内核直接哈希分发，消除单线程 `accept` 瓶颈）与 `EnableCpuAffinity()`（`pthread_setaffinity_np` 绑核）。
- **高性能 IO 路径**：
  - `Buffer::ReadFd` 采用 **`readv` + 64KB 栈缓冲分散读**，小包零二次拷贝；内置网络大端序 `PeekInt32` / `ReadInt32` 便于 LV/RPC 拆包。
  - `Connection::Send` 具备**发送快路径**（输出缓冲为空时直接尝试 `NonBlockSend`，减少拷贝与 `EPOLLOUT` 往返）并支持 `TCP_NODELAY`。
- **生产级稳定性与背压控制**：
  - `Acceptor` 预留 `/dev/null` 占位 fd（`_idle_fd`），`EMFILE` 时优雅接出并关闭连接，杜绝 `epoll` LT 死循环打满 CPU。
  - 完整的 `HighWaterMarkCallback`（防慢消费者 OOM）与 `WriteCompleteCallback` 背压闭环。
  - 严格 RAII 析构顺序 + `EventLoop::Stop()` + **`GracefulShutdown(drain_timeout_ms)` 优雅排干停机**（停接新连接，等待在途响应发完或超时兜底再退出），实测全程 **零 `std::terminate`、零 fd 泄漏**。
- **双定时器引擎**：60 槽秒级 `TimerWheel`（空闲连接保活）+ 毫秒级 `TimerQueue`（`CLOCK_MONOTONIC` + `timerfd` + `std::set`，支持回调内自取消，支撑 RPC 超时与重连退避）。
- **事件驱动非阻塞客户端**：`Connector`（`EPOLLOUT` + `SO_ERROR` 检测 + 指数退避重连）+ `TcpClient`，配合 `LoopThread` 无缝适配上层 RPC 客户端。
- **内置无锁可观测性**：`alignas(64)` 防伪共享原子指标收集器 `Metrics`，原生支持 `ExportPrometheusMetrics()` 导出标准 Prometheus 文本（`examples/http` 已内置 `GET /metrics`）。
- **4MB 双缓冲异步日志**：`AsyncLogger` 前端仅做内存 `memcpy` 与 O(1) 缓冲交换，后台线程锁外批量落盘并支持 100MB 过载保护与优雅刷盘退出。

---

## 整体架构

```mermaid
flowchart TD
    subgraph ServerSide["服务端接入模式（可切换）"]
        M1["模式 A：主从 Reactor\nMain EventLoop + Acceptor"]
        M2["模式 B：SO_REUSEPORT 多核分片\n每工作线程独立 Acceptor + CPU 绑核"]
    end

    Client["事件驱动客户端\nTcpClient + 非阻塞 Connector (指数退避)"] --> ServerSide
    ServerSide --> Pool["LoopThreadPool (工作线程池)"]

    subgraph Worker["工作线程 (One Loop Per Thread)"]
        Loop["EventLoop\nPoller(epoll) + eventfd"]
        TW["TimerWheel (秒级空闲超时)"]
        TQ["TimerQueue (毫秒级定时)"]
        Conn["Connection\nSocket + Channel + Buffer(readv/快路径)\nHighWaterMark 背压 + Any 上下文"]
        Loop --- TW
        Loop --- TQ
        Loop --- Conn
    end

    Pool --> Worker
    Worker --> Obs["无锁 Metrics (alignas(64))\nPrometheus 指标导出"]
    Worker --> Log["AsyncLogger\n4MB 双缓冲异步日志"]
```

---

## 实测性能数据

测试环境：WSL 2 Ubuntu 22.04（i7-12650H 16 核），`g++ 11.4.0` Release (`-O3`)，开启 `TCP_NODELAY`，完整数据与复现命令见 [docs/benchmark.md](docs/benchmark.md)。

| 测试场景 | 配置 | QPS / 吞吐 | P50 延迟 | P99 延迟 |
|---|---|---:|---:|---:|
| **单连接极限延迟** | 4 线程 / 1 并发 / 64B | 6,083 req/s | **0.14 ms** | **0.45 ms** |
| **中并发低延迟** | 4 线程 / 16 并发 / 64B | **52,905 req/s** | **0.28 ms** | **0.61 ms** |
| **高并发同步 RTT** | 4 线程 / 64 并发 / 64B | **92,705 req/s** | 0.62 ms | 1.71 ms |
| **4KB 大包双向吞吐** | 4 线程 / 16 并发 / 4096B | **211.6 MB/s** (27,090 req/s) | 0.53 ms | 1.51 ms |
| **Pipeline 极限批量** | 4 线程 / 16 并发 / 64B × 16 | **786,818 req/s** (96.0 MB/s) | 0.31 ms | **0.66 ms** |
| **双缓冲异步日志** | 4 线程 / 20 万条 × 97B | **1,035 万条/s (957.7 MB/s)** | 相比同步 `fwrite+fflush` **提速 8.3x** | 10 万条并发零丢失 |

---

## 快速开始

### 1. 编译与运行全部 8 套自动化测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# 运行 8 套自动化测试（涵盖优雅退出、fd 零泄漏、毫秒定时、自动重连、readv、背压、Metrics、多核分片、异步日志、并发与安全回归）
./build/test_graceful_shutdown
./build/test_timer_and_client
./build/test_stage4_perf
./build/test_muduo_features
./build/test_metrics_and_drain
./build/test_multi_acceptor
./build/test_async_logger
./build/test_concurrency_audit
```

### 2. 服务端最小示例（支持多核分片 + 异步日志 + 优雅排干）

```cpp
#include "pulsenet/net/Server.h"

int main() {
    pulsenet::EnableAsyncLogging("/tmp/pulsenet.log");
    pulsenet::SetLogLevel(pulsenet::LogLevel::kInfo);

    pulsenet::TcpServer server(8500);
    server.SetThreadCount(4);
    server.EnableMultiAcceptor(true);   // 开启 SO_REUSEPORT 多核无中心分片
    server.EnableCpuAffinity(true);     // 工作线程绑定 CPU 核心
    server.EnableInactiveRelease(30);

    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        conn->Send(buf->ReadPosition(), buf->ReadableSize());
        buf->MoveReadOffset(buf->ReadableSize());
    });

    server.Start();
}
```

### 3. 事件驱动客户端示例（支持非阻塞异步建连 + 指数退避自动重连）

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
    std::this_thread::sleep_for(std::chrono::seconds(1));  // 等待异步建连与收发完成
}
```

### 4. 运行内置示例与压测工具

- **Echo 示例**（端口 `8500`）：`./build/echo_server`
- **HTTP 示例**（端口 `8085`，内置 `GET /metrics` Prometheus 监控页）：
  ```bash
  cd examples/http && ../../build/http_server
  # 浏览器或 curl 访问 http://127.0.0.1:8085/metrics
  ```
- **多场景压测工具**：
  ```bash
  # 用法：./build/bench_pulsenet <线程数> <并发数> <单包字节数> <秒数> <pipeline>
  ./build/bench_pulsenet 4 64 64 3 1
  ```

---

## 目录结构

```text
pulsenet/
├── CMakeLists.txt
├── docs/
│   ├── architecture.md         # 模块定位、主从 Reactor 架构与请求流程图
│   ├── bugfix-log.md           # 核心并发与网络 Bug 踩坑复盘
│   ├── changelog.md            # 8 阶段演进留痕与复盘记录
│   └── benchmark.md            # 多维度 Release 压测报告
├── include/pulsenet/
│   ├── base/                   # Log.h / AsyncLogger.h / Buffer.h / Any.h / Metrics.h
│   └── net/                    # Socket / Channel / Poller / TimerWheel / TimerQueue /
│                               # EventLoop / LoopThread / LoopThreadPool / Connection /
│                               # Acceptor / TcpServer / Connector / TcpClient / Server.h
├── src/                        # 与 include/ 对应的 .cc 实现（产出 libpulsenet.a）
├── examples/                   # echo/、http/ 示例服务（含 /metrics 路由与 wwwroot/）
└── test/                       # 8 套自动化测试、bench_pulsenet 压测工具与 client1–6
```
