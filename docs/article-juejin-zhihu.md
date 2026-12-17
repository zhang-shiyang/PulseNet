# 开源了一个零依赖 C++11 高并发网络引擎 PulseNet：单机 Pipeline 78 万 QPS，内置 Prometheus 监控与异步日志

如果你写过 C++ Linux 服务端，大概率读过 Muduo，也听过 brpc、Seastar 或 Nginx 的设计。但自己想做个轻量级 RPC 或内网服务底座时，经常会卡在一个尴尬的中间地带：

- 经典教学级网络库（或手写 Demo）缺了不少上线真正需要的东西，比如非阻塞重连客户端、毫秒级定时器、高水位背压、优雅排干停机、运行期指标监控；
- 工业级大框架（brpc、Seastar、Folly）虽然强，但依赖重、编译慢、代码动辄几十万行，想快速读透源码或轻量嵌入小项目成本太高。

基于这个想法，我写并开源了一个**零第三方依赖、纯 C++11 + Linux POSIX/epoll** 的高并发 Reactor 网络引擎：**PulseNet**。

- **GitHub 仓库**：[https://github.com/zhang-shiyang/PulseNet](https://github.com/zhang-shiyang/PulseNet)（MIT 协议，拉下来 `cmake` 就能直接编，已接入 GitHub Actions CI）

![PulseNet GitHub 仓库主页](./images/pulsenet-github.jpg)

---

## 1. 上手长什么样？20 行代码起一个高并发服务

先看 API 风格。PulseNet 尽量把底层的 `epoll`、`eventfd`、`timerfd` 和线程切换藏在后面，上层用起来只需要关心回调和开关：

```cpp
#include "pulsenet/net/Server.h"

int main() {
    pulsenet::EnableAsyncLogging("/tmp/pulsenet.log");  // 开启 4MB 双缓冲异步日志

    pulsenet::TcpServer server(8080);
    server.SetThreadCount(4);
    server.EnableMultiAcceptor(true);   // 一键切换 SO_REUSEPORT 多核无中心分片
    server.EnableCpuAffinity(true);     // 工作线程绑定 CPU 核心
    server.EnableInactiveRelease(30);   // 30 秒空闲连接自动踢除

    server.SetMessageCallback([](const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
        std::string req = buf->ReadAsStringAndPop(buf->ReadableSize());
        conn->Send(req);
    });

    // 支持直接导出标准 Prometheus 文本指标，挂到 HTTP /metrics 就能接 Grafana
    // std::string metrics = server.ExportPrometheusMetrics();

    server.Start();
    return 0;
}
```

除了服务端，PulseNet 也内置了同构的事件驱动非阻塞客户端 `TcpClient`（支持 500ms ~ 30s 指数退避自动重连），可以直接配合 `LoopThread` 给上层 RPC 框架当连接底座。

---

## 2. 相比传统 Reactor 轮子，PulseNet 做了哪些不一样的设计？

PulseNet 在经典 **One Loop Per Thread** 模型之上，把 Muduo、Seastar/Nginx、brpc 里最实用、又不需要引入重依赖的几项工程能力收拢到了一起：

### 2.1 双接入模式：主从 Reactor + 一键 `SO_REUSEPORT` 多核分片
默认是经典的主从 Reactor（主线程 `Acceptor` 轮询分发到子线程）；调用 `EnableMultiAcceptor(true)` 后，每个工作线程各自挂载独立的 `SO_REUSEPORT` 监听套接字，由 Linux 内核直接做连接哈希分发，同时配合 `EnableCpuAffinity(true)` 做核心亲和性绑定。

（默认单 Acceptor 模式下不会开启 `SO_REUSEPORT`，防止同端口误启两个进程静默抢流量。）

### 2.2 面向 RPC 与高吞吐优化的 IO 路径
- **分散读**：`Buffer::ReadFd` 采用 `readv` + 64KB 栈上临时缓冲，既不需要给每个连接预分配大块内存，又能尽量一次系统调用把内核缓冲区读干净；
- **内置大端编解码**：`Buffer` 直接提供 `PeekInt32` / `ReadInt32`，给上层长度前缀协议（LV / RPC 帧）做粘包拆包非常顺手；
- **发送快路径**：`Connection::Send` 在输出缓冲区为空时直接尝试一次 `NonBlockSend(..., MSG_NOSIGNAL)`，小包通常一次发完，省去一次 `epoll_ctl` 注册 `EPOLLOUT` 的开销。

### 2.3 生产级稳定性与优雅停机
- **背压控制**：提供 `HighWaterMarkCallback`（高水位告警）和 `WriteCompleteCallback`（低水位恢复），下游消费慢时不会把服务端内存撑爆；
- **`EMFILE` 耗尽防护**：`Acceptor` 预留了 `/dev/null` 占位 fd，文件描述符耗尽时先腾出坑位 `accept` 再优雅关闭，避免水平触发下 `epoll_wait` 空转打满 CPU；
- **优雅排干停机**：调用 `GracefulShutdown(drain_timeout_ms)` 后，立即停掉所有 `Acceptor` 不再接新连接，等已有连接的在途请求回复完毕再退出，超时兜底强制关闭；
- **双精度定时器**：秒级时间轮 `TimerWheel` 管海量空闲连接淘汰，毫秒级 `TimerQueue`（`CLOCK_MONOTONIC + timerfd`）管 RPC 请求超时、心跳和客户端重连退避。

### 2.4 内置无锁可观测性 + 4MB 双缓冲异步日志
- **无锁 `Metrics`**：活跃连接数、累计建连、收发字节数、高水位触发、EMFILE 丢弃、空闲超时全部使用 `alignas(64)` 缓存行对齐的原子计数，避免多核并发写时的伪共享（False Sharing），一行调用导出 Prometheus 格式（仓库里的 `examples/http` 已经内置了 `/metrics` 接口示例）；
- **双缓冲 `AsyncLogger`**：前端线程只做内存拷贝，后台独立线程批量落盘，过载时自动触发缓冲丢弃保护，避免磁盘卡顿拖死 IO 线程。

### 2.5 工程可验证：8 套自动化测试 + 零 fd 泄漏断言
仓库内置了 8 套自动化测试（全部跑在 GitHub Actions CI 上），覆盖优雅退出、毫秒定时与断线重连、`readv` 与背压、优雅排干与 Prometheus 导出、`SO_REUSEPORT` 多核分片、双缓冲异步日志以及跨线程并发析构压力测试。

所有测试都会直接统计 `/proc/self/fd`，断言测试前后 `fd_before == fd_after`，确保没有任何 `epoll_fd`、`eventfd`、`timerfd` 或 `socket` 泄漏。

![PulseNet 自动化测试与零 fd 泄漏验证](./images/pulsenet-tests.png)

---

## 3. 实测性能数据

以下数据均在 **WSL 2（Ubuntu 22.04，i7-12650H，g++ 11.4.0，`-O3` Release）** 本机回环环境、4 个 IO 线程下实测得出（压测工具 `bench_pulsenet` 在仓库里可直接复现）：

| 测试场景 | 配置 | QPS / 速率 | 延迟 / 吞吐 |
| :--- | :--- | :--- | :--- |
| 64B Ping-Pong RTT | 1 并发连接 | 6,753 QPS | P50 0.14 ms / P99 0.45 ms |
| 64B Ping-Pong RTT | 16 并发连接 | 52,905 QPS | P50 0.25 ms / P99 0.61 ms |
| 64B Ping-Pong RTT | 64 并发连接 | 87,683 ~ 92,705 QPS | P99 1.71 ~ 1.92 ms |
| 4KB 大包双向收发 | 16 并发连接 | 27,090 QPS | **211.6 MB/s** 双向吞吐 |
| 64B Pipeline × 16 | 16 并发连接 | **777,847 ~ 786,818 QPS** | P99 0.62 ~ 0.66 ms |
| 4MB 双缓冲异步日志 | 4 线程 × 20 万条 | **932 万 ~ 1,035 万条/s** | 862 ~ 957 MB/s（较同步 `fwrite+fflush` 提速 **8.0x ~ 8.8x**） |

![PulseNet 异步日志与 Echo 压测实测输出](./images/pulsenet-bench.png)

压测里也有两个比较真实的观察，顺带分享出来供参考：
1. 64B 同步 RTT（~9 万 QPS）和 Pipeline × 16（~78 万 QPS）相差将近 9 倍，说明单包模式下大部分耗时都在系统调用和 `epoll_wait` 往返上，Reactor 框架本身的开销很轻。
2. 在单机回环测试短连接建连速率（CPS）时，`SO_REUSEPORT` 和主从 Reactor 都卡在 ~1.5 万 conn/s 左右，瓶颈在客户端侧 `connect()` 和本机 `TIME_WAIT` 端口复用，真正拉开差距需要在多台物理机打流的高 CPS 场景下。

---

## 4. 适合谁用？以及当前的边界

如果你符合下面两种情况，PulseNet 应该会挺顺手：
- 正在学 Linux C++ 高并发网络编程，想找一个**结构清晰、零外部依赖、单测和文档齐全、且比经典 Muduo 多了现代工程特性（Prometheus、优雅排干、SO_REUSEPORT、异步日志）**的仓库来读源码或做二次开发；
- 需要一个轻量级的 C++11 内网传输层，给自己的 RPC 框架、IM 服务或网关当底层通信库。

也坦诚交代目前没做的部分：
- 目前只针对 **Linux 内网场景**，为了保持零第三方依赖与内核通用性，暂未引入 OpenSSL（TLS）、IPv6 和 `io_uring`；
- 现有压测数据全部来自 WSL 2 本机回环，后续有条件会补上双机物理网卡环境的长稳压测。

---

## 5. 项目与文档直达

仓库里除了核心源码、Echo / HTTP（含 `/metrics`）示例、8 套自动化测试和压测工具外，还整理了完整的中文架构图、压测报告和开发过程踩坑记录：

- **GitHub 仓库**：[https://github.com/zhang-shiyang/PulseNet](https://github.com/zhang-shiyang/PulseNet)
- **架构与流程图**：`docs/architecture.md`
- **压测报告**：`docs/benchmark.md`
- **Bug 复盘记录**：`docs/bugfix-log.md`

如果觉得项目结构或实现思路对你有参考价值，欢迎点个 **Star** 支持一下，也非常欢迎提 Issue 交流或直接指出代码里可以改进的地方。
