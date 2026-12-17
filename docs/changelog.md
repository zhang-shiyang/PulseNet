# PulseNet 改造留痕与复盘记录

本文按时间线记录 `PulseNet` 从原始单头文件项目一步步演进的完整过程：每一步记录**“改造前现状 → 为什么要改 → 具体改动 → 验证结果 → 对应 Commit”**，方便随时复盘。

- 架构与模块流程见 [architecture.md](architecture.md)
- 底层 Bug 深度分析见 [bugfix-log.md](bugfix-log.md)

---

## 基线版本（改造前）

- **原始形态**：全部核心网络代码集中在单个头文件 `source/server.hpp`（1158 行），上层应用 `echo/`、`http/`（846 行单头文件 `http.hpp`）平铺在 `source/` 下，各目录使用独立的简易 `Makefile` 编译。
- **存在的主要痛点**：
  1. 库代码与上层示例混在一起，不方便外部项目（如 `rpc`）复用；
  2. 单头文件多编译单元引入易出现符号重定义，代码阅读和增量编译成本高；
  3. 存在多处拼写错误、全局命名空间污染（无 `namespace`）和若干高并发/网络底层 Bug；
  4. 缺少优雅退出、事件驱动客户端（`TcpClient`）与毫秒级定时器，暂时无法直接承接 `rpc` 客户端。

---

## 阶段 1：目录分层、模块化拆分、命名规范化与核心 P0 Bug 修复

- **对应 Commit**：`903ff8c`（`PulseNet: 模块化拆分、命名规范化、修复核心P0 Bug并补充CMake与文档`）
- **为什么改**：先把“核心库”和“上层示例”划清边界，将单头文件拆成标准 `.h/.cc` 静态库工程并清理命名问题，同时修掉底层最致命的网络与并发 Bug，为后续优雅退出和 `TcpClient` 打好底座。

### 具体改动清单

1. **目录重构与构建升级**
   - 移除旧的 `source/` 目录及各处零散 `Makefile`。
   - 建立分层目录：`include/pulsenet/{base,net}/` + `src/{base,net}/`（核心库）、`examples/{echo,http}/`（上层示例）、`test/`（手工测试客户端）、`docs/`（文档）。
   - 新增顶层 `CMakeLists.txt`，统一产出静态库 `libpulsenet.a` 以及 `echo_server`、`http_server`、`client1`–`client6`。
   - `.gitignore` 新增 `build/` 忽略构建产物。

2. **核心库模块化拆分（一类一文件，`.h/.cc` 分离）**
   - `base/` 层（无网络依赖）：`Log.h`、`Any.h`、`Buffer.h/.cc`。
   - `net/` 层（单向依赖，无循环依赖）：`Socket`、`Channel`、`Poller`、`TimerWheel`、`EventLoop`、`LoopThread`、`LoopThreadPool`、`Connection`、`Acceptor`、`TcpServer`，外加一键聚合头 `Server.h`。
   - 将原全局 `SIGPIPE` 忽略初始化移入 `src/net/TcpServer.cc` 匿名命名空间，避免多编译单元重复构造。

3. **命名空间隔离与拼写规范化**
   - 核心网络库统一放入 `namespace pulsenet`，日志宏统一加前缀（`PULSENET_INF_LOG` / `PULSENET_DBG_LOG` / `PULSENET_ERR_LOG`）并改用线程安全的 `localtime_r`，头文件保护改用 `#pragma once`。
   - 修正拼写与误导命名：`WeakUpEventFd` → `WakeUpEventFd`、`ConnStatu` → `ConnStatus`、`ReadTimefd` → `ReadTimerFd`、`ReadAbleSize` → `ReadableSize`、`PtrConnection` → `ConnectionPtr`、`block_flag` → `nonblock`、`FindCRLF` → `FindLF`、`NetWork` → `IgnoreSigPipe`；同步修正 `examples/http/http.hpp` 中的 `DEFAULT_TIMEOUT`、`WriteResponse`、`Unknown`、`Reset` 等拼写。

4. **修复 5 个核心 P0 Bug**（详细根因与分析见 [bugfix-log.md](bugfix-log.md)）
   - `Socket::CreateServer`：`ReuseAddress()` 移到 `Bind()` 之前生效；
   - `Socket::Recv`：`ret == 0`（对端 FIN）单独判断返回 `-1`，防止受旧 `errno` 干扰残留死连接；
   - `Acceptor`：消除构造列表操作未初始化 `_socket` 的 UB，改用 `accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)` 与非阻塞循环 `accept`；
   - `Connection` & `TcpServer`：跨线程任务统一捕获 `shared_from_this()`、定时器改用 `weak_ptr` 防 UAF/循环引用、`ReleaseInLoop()` 增加幂等保护、`_status` 改原子、先入 `_conns` 再 `Established()`；
   - `TimerWheel`：`TimerRefreshInLoop` 增加 `weak_ptr::lock()` 判空及 `delay` 边界保护。

5. **文档沉淀**
   - 新增 `docs/architecture.md`（模块定位、主从 Reactor 架构图、请求时序图、连接状态机）。
   - 新增 `docs/bugfix-log.md`（P0 Bug 踩坑复盘）。
   - 同步更新 `PulseNet/README.md` 与仓库根目录 `目录.md`。

### 验证结果
- **环境**：WSL 2 (`Ubuntu-22.04`)，`g++ 11.4.0` + `CMake 3.22.1`。
- **编译**：`cmake -S . -B build && cmake --build build -j`，`libpulsenet.a` 在 `-Wall -Wextra` 下 **0 错误、0 警告**。
- **运行**：`echo_server` 连续两次立即启停 8500 端口收发正常（验证 `SO_REUSEADDR` 修复）；`http_server` 正常响应 `GET /hello` 返回 `200 OK`。

---

## 阶段 2：优雅退出与资源回收（RAII 析构清理）

- **为什么改**：原版 `EventLoop::Start()` 为死循环且 `LoopThread` 无析构函数，当 `rpc` 客户端动态销毁或编写单元测试时，`std::thread` 处于 `joinable` 状态会直接触发 `std::terminate()` 崩溃；同时 `Poller`/`EventLoop`/`TimerWheel` 未关闭 `epfd`/`eventfd`/`timerfd`，长期运行会泄漏 fd 导致 `Too many open files`。

### 具体改动清单
1. **`EventLoop`（`include/pulsenet/net/EventLoop.h`、`src/net/EventLoop.cc`）**
   - 新增原子退出标志 `_quit` 与 `Stop()`（置标志并在跨线程调用时通过 `eventfd` 唤醒阻塞中的 `epoll_wait`）。
   - 调整成员声明顺序：`_poller` 先于 `_event_channel` / `_timer_wheel` 声明，确保析构时先注销所有 `Channel`，最后关闭 `_epfd`。
   - 新增 `~EventLoop()` 移除 `_event_channel` 并关闭 `_event_fd`；禁用拷贝。
2. **`LoopThread` & `LoopThreadPool`（`LoopThread.h/.cc`、`LoopThreadPool.h/.cc`）**
   - `LoopThread::~LoopThread()` 自动等待 `_loop` 就绪、调用 `_loop->Stop()` 并 `_thread.join()`，处理提前析构的竞态边界。
   - `LoopThreadPool` 改用 `std::vector<std::unique_ptr<LoopThread>>` 管理线程，析构自动停止并回收全部工作线程。
3. **`Poller`、`TimerWheel`、`Acceptor`、`TcpServer`**
   - `Poller::~Poller()` 关闭 `_epfd`，`epoll_create` 升级为 `epoll_create1(EPOLL_CLOEXEC)`，`RemoveEvent` 仅对已注册 fd 执行 `EPOLL_CTL_DEL`。
   - `TimerWheel::~TimerWheel()` 析构前先 `Cancel()` 所有未执行定时任务，移除 `_timer_channel` 并关闭 `_timerfd`；`timerfd_create` 加上 `TFD_NONBLOCK | TFD_CLOEXEC`。
   - `Acceptor::~Acceptor()` 注销监听 `_channel`。
   - `TcpServer` 新增 `Stop()`、`BaseLoop()` 与 `~TcpServer()`（解除剩余连接回调并释放，按 `_conns` → `_pool` → `_acceptor` → `_baseloop` 顺序安全析构）。
4. **自动化测试（`test/test_graceful_shutdown.cpp`、`CMakeLists.txt`）**
   - 新增 `test_graceful_shutdown`：验证 20 轮 `LoopThread` 连续创建/销毁及 `TcpServer`（2 工作线程）真实收发后 `Stop()` 停机的稳定性与 fd 零泄漏。

### 验证结果
- **编译**：WSL 2 (`g++ 11.4.0` + `CMake 3.22.1`)，`-Wall -Wextra` 下 `libpulsenet.a` 与 `test_graceful_shutdown` **0 错误、0 警告**。
- **实测输出**：
  - `[TestLoopThread] fd_before=4 fd_after=4`（20 轮循环零崩溃、零 fd 泄漏）
  - `[TestTcpServer] fd_before=4 fd_after=4`（TCP 真实收发 + 优雅停机零 fd 泄漏）
  - `ALL GRACEFUL SHUTDOWN TESTS PASSED!`

---

## 阶段 3：毫秒级定时器 `TimerQueue` 与事件驱动客户端 `Connector` / `TcpClient`

- **为什么改**：
  1. 原来只有 60 槽、1 秒精度的 `TimerWheel`，只够做粗粒度的空闲连接保活，撑不起 RPC 常见的 100ms~5000ms 请求超时、心跳和重连退避；
  2. 原来只有服务端 `TcpServer`，客户端仅靠阻塞式 `Socket::CreateClient`，无法事件驱动地接入 `rpc` 的 `BaseClient`（连接建立/消息到达/断开回调、异步重连）。

### 具体改动清单
1. **毫秒级定时器 `TimerQueue`（`include/pulsenet/net/TimerQueue.h`、`src/net/TimerQueue.cc`）**
   - 基于 `CLOCK_MONOTONIC` + `timerfd` + `std::set` 有序集合实现毫秒级定时调度；
   - 支持一次性定时、周期定时、外部取消以及**回调内部自取消周期定时器**（`_calling_expired_timers` + `_canceling_timers` 保护）；
   - 集成进 `EventLoop`（`RunAfterMs` / `RunEveryMs` / `CancelTimer`）与 `TcpServer`（`RunAfterMs`），析构时安全注销 Channel 并关闭 `timerfd`。
2. **非阻塞异步连接器 `Connector`（`include/pulsenet/net/Connector.h`、`src/net/Connector.cc`）**
   - 使用非阻塞 `connect()`，通过监听 `EPOLLOUT` + `getsockopt(..., SO_ERROR, ...)` 检测建连结果；
   - 建连失败时借助 `EventLoop::RunAfterMs` 做指数退避重试（默认 500ms 起步，翻倍至上限 30s）；
   - 移除 `Channel` 时通过 `QueueInLoop` 延迟 `delete`，防止在 `Channel::HandleEvent` 内部自毁。
3. **事件驱动客户端 `TcpClient`（`include/pulsenet/net/TcpClient.h`、`src/net/TcpClient.cc`）**
   - 整合 `EventLoop` + `Connector` + `Connection`，提供 `Connect()`、`Disconnect()`、`Stop()`、`EnableRetry()`、线程安全 `GetConnection()` / `Connected()` 及全套事件回调；
   - 支持断线自动重连，析构时在所属 `EventLoop` 线程内解除回调并释放连接，避免跨线程 data race 与悬空回调。
4. **自动化测试（`test/test_timer_and_client.cpp`、`CMakeLists.txt`、`Server.h`）**
   - 将新增模块加入 `libpulsenet.a` 与聚合头 `Server.h`，新增 `test_timer_and_client` 验证毫秒定时、回调自取消、`TcpClient` 收发及指数退避重连。

### 验证结果
- **编译**：WSL 2 (`g++ 11.4.0` + `CMake 3.22.1`)，`-Wall -Wextra` 下 `libpulsenet.a` 与两套自动化测试均 **0 错误、0 警告**。
- **实测输出**：
  - `TestTimerQueue`：80ms 一次性定时实测 `81 ms` 触发；40ms 周期定时在第 3 次回调内自取消，实测 `repeat_count=3`；`fd_before=4 fd_after=4`；
  - `TestTcpClientEcho`：异步建连收发 `hello-from-tcpclient` 成功，`fd_before=4 fd_after=4`；
  - `TestTcpClientRetry`：服务端未启动时自动触发 `50ms → 100ms` 指数退避重试，服务端延迟启动后自动连上并回显 `retry-ok`，退出后 `fd_before=4 fd_after=4`。

---

## 阶段 4：发送快路径优化、协议辅助与日志可控（对接 RPC 收口）

- **为什么改**：
  1. 原来 `Connection::Send()` 每次都要构造临时 `Buffer` 再拷贝进 `_out_buffer` 并注册 `EPOLLOUT`，多一次内存拷贝和一次 `epoll_wait` 往返；
  2. 原来 `Buffer` 缺少网络大端序 `int32` 读写接口，对接 `rpc::BaseBuffer` 时需手动转字节序；且读空时不重置偏移量，容易触发不必要的数据搬移；
  3. 原来日志级别编译期写死为 `DBG`，压测时 `stdout` 打印会严重拖慢 QPS；
  4. Release 模式下 `Acceptor.cc` 里 `assert(ret == true)` 会被 `-DNDEBUG` 剥离，存在隐藏风险。

### 具体改动清单
1. **`Connection` 发送快路径与低延迟开关（`Connection.h/.cc`、`Socket.h/.cc`）**
   - 同线程 `Send()` 直接调用 `SendInLoop(data, len)` 零中间拷贝；
   - `SendInLoop()` 当输出缓冲区为空且未开启 `EPOLLOUT` 时，直接尝试一次 `NonBlockSend`，仅在未写完（`EAGAIN`）时才把剩余数据放入 `_out_buffer` 并开启 `EPOLLOUT`；
   - 新增 `Connection::Send(const std::string &)`、`Connection::GetLoop()` 与 `Socket/Connection::SetTcpNoDelay(bool)`（关 Nagle 算法降小包延迟）。
2. **`Buffer` 协议解析增强（`Buffer.h/.cc`）**
   - 新增网络大端序 `PeekInt32()`、`RetrieveInt32()`、`ReadInt32()`，直接对齐 `rpc::BaseBuffer`；
   - `MoveReadOffset()` 读空时自动重置 `_reader_idx = _writer_idx = 0`，减少数据搬移。
3. **日志级别运行时可调（`Log.h`）**
   - 新增 `pulsenet::LogLevel` 与 `pulsenet::SetLogLevel()` / `GetLogLevel()`（原子变量，默认 `kInfo`，压测可设为 `kError`/`kOff`）。
4. **Release 安全加固与压测验证（`Acceptor.cc`、`test/test_stage4_perf.cpp`）**
   - `Acceptor::CreateListenSocket()` 将 `assert(ret)` 替换为显式错误日志 + `abort()`，避免 Release `-DNDEBUG` 吞掉检查；
   - 新增 `test_stage4_perf` 验证 `Buffer` 大端解析、日志级别切换及 40,000 次并发 TCP Ping-Pong 压测。

### 验证结果（Release 模式，WSL 2 `g++ 11.4.0`）
- **编译**：`libpulsenet.a` 与全部 3 套自动化测试均 **0 错误、0 警告**；
- **全量测试**：`test_graceful_shutdown`、`test_timer_and_client`、`test_stage4_perf` 全部通过，零 fd 泄漏；
- **Ping-Pong 并发压测**（4 服务端工作线程 + 8 并发客户端长连接，64B 负载，40,000 次完整 RTT 校验）：
  - **QPS**：`33,505 req/s`（总耗时 `1.194s`）
  - **平均延迟**：`225.0 µs`
  - **P50 延迟**：`214.0 µs`
  - **P99 延迟**：`432.3 µs`

---

## 阶段 5：补齐 Muduo 核心工程特性（`readv` 分散读、`EMFILE` 防忙等、高水位背压）

- **为什么改**：
  1. 原 `Connection::HandleRead` 每次先读入栈上 64KB 数组再拷贝进 `_in_buffer`，小包多了一次内存拷贝；
  2. 原 `Acceptor` 在进程 fd 耗尽（`EMFILE`）时，`epoll` LT 模式会反复触发可读事件把主线程 CPU 打满 100%；
  3. 原 `Connection::_out_buffer` 缺少背压控制，遇到慢消费者时输出缓冲区会无限扩张导致 OOM。

### 具体改动清单
1. **`Buffer::ReadFd` 分散读（`Buffer.h/.cc`、`Connection.cc`）**
   - 使用 `readv` 将 `_in_buffer` 尾部空闲空间与 64KB 栈上 `extrabuf` 联合读取：普通小包直接零二次拷贝落入 `_in_buffer`，大包溢出部分再追加扩容。
2. **`Acceptor` 预留 `_idle_fd` 优雅处理 `EMFILE`（`Acceptor.h/.cc`、`Socket.h/.cc`）**
   - 构造时打开 `/dev/null` 占位 fd（析构时关闭）；`accept4` 遇到 `EMFILE` 时先关闭 `_idle_fd` 腾出名额，将全连接队列中的连接接出并立刻关闭，再重新打开 `_idle_fd`，防止 LT 模式忙等。
3. **`Connection` & `TcpServer` 背压与写完成回调（`Connection.h/.cc`、`TcpServer.h/.cc`）**
   - 新增 `HighWaterMarkCallback`（默认 64MB，仅在跨越阈值瞬间触发一次）和 `WriteCompleteCallback`（输出缓冲发空后异步通知业务继续生产）。
4. **自动化测试（`test/test_muduo_features.cpp`、`CMakeLists.txt`）**
   - 验证 8KB `readv` 分散读、4MB 慢消费触发 `HighWaterMark`（`hits=1`）→ 消费完毕触发 `WriteComplete`（`hits=1`）以及含 `_idle_fd` 在内的全链路零 fd 泄漏（`fd_before=4 fd_after=4`）。

---

## 后续改造路线图（待办）

每完成一项后，将按上面的格式把改造细节、验证结果与 Commit 哈希追加记录到本文档中：

- [x] **阶段 2：优雅退出与资源回收**
  - `EventLoop::Stop()`（原子退出标志 + `eventfd` 唤醒）与析构关闭 fd；
  - `LoopThread::~LoopThread()` 自动停止循环并 `join()`（解决销毁客户端时 `std::terminate()` 崩溃）；
  - `LoopThreadPool` 改用 `unique_ptr`，`Poller` / `TimerWheel` / `Acceptor` 补齐析构清理。
- [x] **阶段 3：毫秒级定时器与事件驱动客户端**
  - 新增 `TimerQueue`（支持 `RunAfterMs` / `RunEveryMs` / `CancelTimer`，支撑 RPC 请求超时与重连退避）；
  - 新增非阻塞 `Connector` + `TcpClient`（支撑 `rpc` 客户端接入）。
- [x] **阶段 4：性能优化与对接 RPC 收口**
  - `Connection` 发送快路径优化 + `TCP_NODELAY`；
  - `Buffer` 补充大端 `int32` 读写接口与读空归零、日志级别运行时可调；
  - 完成 Release 模式 40,000 次并发 RTT 压测（QPS 33,505 req/s，P99 432.3 µs）。
- [ ] **下一阶段：接入 `rpc` 项目并与原生 `muduo` 做对比压测**
