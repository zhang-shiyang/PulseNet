# 把一个 1700 行的 C++ Reactor 单文件重构了半个月，记录踩过的几个深坑和实测数据

之前写过一个 C++ 的 Reactor 网络模块，用来配合自己的 RPC 项目做底层通信。最开始为了图省事，所有类（`Buffer`、`Socket`、`Channel`、`Poller`、`TimerWheel`、`EventLoop`、`Connection`、`TcpServer`）全塞在一个 1700 行的 `server.hpp` 里。

能跑 echo，也能接简单 HTTP，我本来以为这事就算完了。后来真的准备把它当成 RPC 项目的底层库接进去时，才发现一堆问题：单头文件改一行编译全项目、没有非阻塞客户端、进程一退出就段错误、稍微压一下就有诡异的崩溃。

干脆花时间把它彻底拆开重写了一遍，独立成了一个零依赖的 C++11 网络库 **PulseNet**。下面记录一下重构过程中实际踩到的几个比较典型的坑、改法，以及最后的压测结果。

![PulseNet GitHub 仓库主页](./images/pulsenet-github.jpg)

---

## 1. 先拆文件，再把几个隐藏 Bug 翻出来

把 1700 行拆成 `include/pulsenet/{base,net}/` 和 `src/{base,net}/` 的 `.h/.cc` 结构后，第一件事是把之前“凑合能跑”的地方逐行过了一遍。挑几个当时查得比较头疼的：

### 1.1 `SO_REUSEADDR` 放在 `bind()` 后面，其实一直没生效

老代码在 `CreateServer()` 里是先 `Bind()` 再 `ReuseAddress()`。平时正常停进程看不出来，一旦服务端带着活跃连接异常退出、端口进 `TIME_WAIT`，立刻重启就会直接报 `Address already in use`。

`setsockopt(SO_REUSEADDR)` 必须在 `bind()` 之前调用，否则内核在绑定端口那一刻根本看不到这个选项。这里还顺带踩了另一个坑：我一开始把 `SO_REUSEPORT` 也默认打开了，后来复盘才意识到，在单 Acceptor 模式下默认开 `SO_REUSEPORT` 很危险——不小心在同一端口起两个进程时，内核不会报 `EADDRINUSE`，而是默默把流量五五开分给新老两个进程。最后改成只有在显式开启多核分片 `EnableMultiAcceptor()` 时才开 `SO_REUSEPORT`。顺手把 `accept()` 也换成了 `accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)`，省掉一次 `fcntl` 系统调用，也避免子进程继承 fd。

### 1.2 `recv() == 0` 没和 `errno` 分开判断

原来的读回调里大概是这么写的：

```cpp
ssize_t ret = _socket.NonBlockRecv(buf, sizeof(buf));
if (ret <= 0) {
    if (errno == EAGAIN || errno == EINTR) return;
    ShutdownInLoop();
}
```

这里有个很容易忽略的问题：`recv()` 返回 `0` 表示对端发了 FIN 正常关闭连接，此时内核**不会重置 `errno`**。如果前一次读刚好留下一个 `EAGAIN`，这里就会把 `ret == 0` 误判成“暂时没数据”，连接一直不释放，变成半关闭僵尸连接。

改成严格区分 `ret > 0`、`ret == 0`（直接走关闭流程）和 `ret < 0`（再看 `errno`）之后就干净了。

### 1.3 跨线程回调里的 `this` 悬空

业务线程调用 `conn->Send()` 或 `conn->Shutdown()` 时，需要把任务切回该连接所属的 `EventLoop` 线程执行。老代码里 lambda 直接捕获了裸指针 `[this]`：

```cpp
// 老写法：如果任务排队期间连接已经析构，执行时直接 UAF
_loop->RunInLoop([this, data]() { SendInLoop(data); });
```

高并发下连接随时可能被对端断开，等 IO 线程从任务队列里取出这个 lambda 时，对象可能已经没了。

修法也比较标准：
- `Connection` 继承 `std::enable_shared_from_this<Connection>`，跨线程投递一律捕获 `self = shared_from_this()`；
- 定时器（如空闲超时踢连接）里只捕获 `std::weak_ptr<Connection>`，避免定时器把已经断开的连接强行续命；
- `_status` 改成 `std::atomic<ConnStatus>`，`ReleaseInLoop()` 做好幂等判断，防止读错误和写错误在同一轮 `epoll_wait` 里重复触发释放。

### 1.4 Release 模式 `-DNDEBUG` 把 `assert()` 里的函数调用优化没了

这个坑最离谱，但确实踩了。最开始在 `Acceptor` 构造里写了类似：

```cpp
assert(_listen_fd >= 0);
```

如果把带副作用的初始化调用不小心写进 `assert(...)` 里，Debug 模式跑得欢，一到 `cmake -DCMAKE_BUILD_TYPE=Release` 开启 `-DNDEBUG`，整行直接被预处理器删掉，运行时直接炸。后面把所有核心初始化和测试断言都换成了不依赖 `NDEBUG` 的显式检查宏 `CHECK(...)`。

---

## 2. 优雅退出和 fd 泄漏检查

老版本还有一个硬伤：`EventLoop::Start()` 是个 `while (1)` 死循环，没有退出机制。程序退出全靠 `Ctrl+C` 硬杀，析构函数基本没机会跑。

给 `EventLoop` 加上 `Stop()`（置原子标志位 + `eventfd` 唤醒阻塞在 `epoll_wait` 里的线程）之后，析构时果然立刻暴露了新问题——**成员变量析构顺序踩雷**。

`EventLoop` 里有三个核心成员：`_poller`、`_event_channel`、`_timer_wheel`。C++ 析构顺序与声明顺序相反：

```cpp
// 如果 _poller 声明在后面，它会先于 _timer_wheel 析构
// 等 ~TimerWheel() 试图从 Poller 里移除 timerfd 时，_poller 已经是野对象了
Poller _poller;                          // 必须第一个声明，最后析构
std::unique_ptr<Channel> _event_channel;
TimerWheel _timer_wheel;
TimerQueue _timer_queue;
```

调顺声明顺序，并在 `~LoopThread()` 里自动 `Stop() + join()` 后，为了确认没有漏关任何 `epoll_fd`、`eventfd`、`timerfd` 或 `listen_fd`，我在单元测试里加了个简单的土办法：直接统计 `/proc/self/fd` 目录下的文件数，断言 `TcpServer` 启停前后 `fd_before == fd_after`。

后面每加一个新功能（包括 `EMFILE` 预留的 `/dev/null` 空闲 fd、毫秒级定时器），这个断言都会顺带跑一遍，很省心。

![PulseNet 自动化测试与零 fd 泄漏验证](./images/pulsenet-tests.png)

---

## 3. 补齐到能给 RPC 当底座

修完底层稳定性后，对照 RPC 场景补了几块之前完全缺失的能力：

1. **毫秒级 `TimerQueue`**：原来只有秒级时间轮，适合踢空闲连接，但 RPC 请求超时（比如 50ms、200ms）和客户端重连退避都需要毫秒精度。用 `timerfd` + `std::set<Entry>` 补了一套 `RunAfterMs` / `RunEveryMs` / `CancelTimer`，并处理了在回调内部取消自身的场景。
2. **非阻塞 `Connector` + `TcpClient`**：RPC 客户端也需要挂在同一个 Reactor 模型里。非阻塞 `connect()` 返回 `EINPROGRESS` 后监听 `EPOLLOUT`，再用 `getsockopt(SO_ERROR)` 确认建连结果，失败走 500ms 到 30s 的指数退避重连。
3. **`Buffer` 分散读和大端编解码**：`Buffer::ReadFd` 改成 `readv` 配合 64KB 栈上临时缓冲，既不用给每个连接预分配大内存，也能尽量一次 syscall 把数据读干净；顺手加了 `PeekInt32` / `ReadInt32`，给上层长度前缀协议（LV / RPC 帧）拆包用。
4. **背压与 `EMFILE` 防护**：写了 `HighWaterMarkCallback` 和 `WriteCompleteCallback`，下游消费慢时不至于把发送缓冲区撑爆；`Acceptor` 预留了一个 `/dev/null` fd，真遇到 `EMFILE` 时先腾出坑位 `accept` 再 `close`，避免水平触发下 `epoll_wait` 空转打满 CPU。
5. **发送快路径**：`Connection::SendInLoop` 在输出缓冲区为空时先直接尝试一次 `NonBlockSend`，小包通常一次就发完，省掉一次 `epoll_ctl` 注册 `EPOLLOUT` 的开销。

---

## 4. 顺手加的三个工程组件和实测数据

核心能力齐了之后，参考了 Muduo、brpc 和 Nginx 的一些做法，补了三个实际排障和上线时比较好用的东西：

- **无锁 `Metrics` + Prometheus 导出**：用 `alignas(64)` 做缓存行对齐，避免多线程原子计数器的伪共享（false sharing）。HTTP 示例里直接挂了个 `GET /metrics` 接口，打开就能看到活跃连接数、收发字节数、高水位触发次数、空闲超时次数。
- **优雅排干停机 `GracefulShutdown(timeout_ms)`**：发版停服时先停 `Acceptor` 不再接新连接，等现有连接把在途请求回完再退出，超时兜底强制关闭。
- **`SO_REUSEPORT` 多核分片 + CPU 绑核 + 4MB 双缓冲异步日志**：`EnableMultiAcceptor()` 可以让每个 IO 线程各自监听同一端口，`EnableCpuAffinity()` 绑核；异步日志前端写 4MB 内存缓冲，后台线程批量落盘。

下面是在本地 **WSL 2（Ubuntu 22.04，i7-12650H，g++ 11.4.0，`-O3` Release）** 上跑出来的实测结果（同一台机器 loopback 回环，4 个 IO 线程）：

| 测试场景 | 配置 | QPS / 速率 | 延迟 / 吞吐 |
| :--- | :--- | :--- | :--- |
| 64B Ping-Pong RTT | 1 并发连接 | 6,753 QPS | P50 0.14 ms / P99 0.45 ms |
| 64B Ping-Pong RTT | 16 并发连接 | 52,905 QPS | P50 0.25 ms / P99 0.61 ms |
| 64B Ping-Pong RTT | 64 并发连接 | 87,683 ~ 92,705 QPS | P99 1.71 ~ 1.92 ms |
| 4KB 大包收发 | 16 并发连接 | 27,090 QPS | 211.6 MB/s 双向吞吐 |
| 64B Pipeline × 16 | 16 并发连接 | 777,847 ~ 786,818 QPS | P99 0.62 ~ 0.66 ms |
| 4MB 双缓冲异步日志 | 4 线程 × 20 万条 | 932 万 ~ 1,035 万条/s | 862 ~ 957 MB/s（较同步 `fwrite+fflush` 提速 **8.0x ~ 8.8x**） |

![PulseNet 异步日志与 Echo 压测实测输出](./images/pulsenet-bench.png)

压测过程中有两个和预期不太一样的观察，也顺便记一下：

1. **单机回环下 `SO_REUSEPORT` 的短连接建连速率（CPS）并没有比主从 Reactor 更快**，两边都卡在 ~1.5 万 conn/s 左右。排查下来瓶颈其实在压测客户端侧的 `connect()` 系统调用和本机 `TIME_WAIT` 端口复用上，服务端单线程 `accept` 在这个量级根本没打满。这项优化得在多台物理机打流、且服务端每秒建连上十万的场景下才能看出差距。
2. **64B 同步 RTT 和 Pipeline × 16 差了将近 9 倍**（9 万 vs 78 万 QPS），说明在单包模式下大部分时间都花在内核态/用户态切换和 `epoll_wait` 往返上，真正消耗在 Reactor 自身代码上的 CPU 很少。

---

## 5. 上线前又翻出来的 4 个隐蔽并发坑

全部功能写完、常规单测全绿之后，我把 35 个文件从头到尾又过了一遍并发和生命周期，结果真翻出几个单测没覆盖到的坑：

1. **静态库下纯 `TcpClient` 进程丢了 `SIGPIPE` 防护**：之前忽略 `SIGPIPE` 的全局对象写在 `TcpServer.cc` 里。静态链接时，如果一个独立客户端程序只用了 `TcpClient` 没用到 `TcpServer`，链接器压根不会把 `TcpServer.cc.o` 链进去，对端一发 RST 客户端就直接被内核杀掉。最后给 `Socket::Send` 默认加上 `MSG_NOSIGNAL`，并把 `signal(SIGPIPE, SIG_IGN)` 移到了 `EventLoop` 构造里的 `std::call_once`。
2. **跨线程析构 `TcpClient` / `TcpServer` 时的悬空 `this`**：业务线程析构 `TcpClient` 时如果只异步往 IO 线程丢一个解绑任务就立刻释放内存，期间 IO 线程刚好触发对端断连就会回调到已销毁的 `this`；而 `EventLoop::Start()` 退出循环前如果没有把 `_tasks` 排空，残留的清理任务也可能漏跑。后面给 `EventLoop` 补了受锁保护的 `_looping` 状态、退出前任务排空和 `QueueInLoopIfLooping()`，跨线程析构时同步等 IO 线程解绑完再释放，既没 UAF 也不会因为 Loop 提前停掉而死锁。
3. **`TimerWheel` 取消后同 ID 重建定时失效**：原来 `TimerCancel` 只把任务标成 `_canceled = true`，没立刻从 `_timers` 哈希表里删掉。如果连接取消空闲检测后很快又重新开启，`HasTimer(id)` 会误判旧任务还活着，结果一直给一个已经取消的废任务续命。改成取消时立刻移出 `_timers`，并在旧任务到期析构时检查 `weak_ptr::expired()`，避免误删同 ID 新任务。
4. **异步日志无锁快路径和动态关闭的竞态**：原来写日志直接原子读取裸指针 `AsyncLogger*`，如果此时另一条线程调用 `DisableAsyncLogging()` 释放了对象就会 UAF。改成 `std::shared_ptr<AsyncLogger>` 配合 `std::atomic_load_explicit` / `std::atomic_exchange_explicit` 后，多线程边写边动态切日志文件也没问题，吞吐依然在 930 万条/s 以上。

这 4 个场景都补进了第 8 套专门的回归测试 `test_concurrency_audit` 里，并接入了 GitHub Actions CI。

---

## 6. 目前的局限和没做的东西

说实话，PulseNet 现在的定位是一个**干净、可验证、适合拿来读源码或给内网 RPC 当底座的 C++11 网络库**，离真正全能的工业框架还有几处明显的边界：

- **测试环境仅限 WSL 2 回环**：目前所有压测都在本地 WSL 2 loopback 上跑的，还没在双机万兆物理网卡和真实丢包/乱序环境下做过长时间烤机。
- **`Buffer` 还没做自动缩容策略**：如果某个长连接偶尔收发了一次几十 MB 的大包，后续一直只传小包，底层 `std::vector` 占用的内存不会自动归还，后面打算加个阈值收缩机制。
- **不支持 TLS / IPv6 / `io_uring`**：项目定位是零第三方依赖的内网传输层，为了不引入 OpenSSL 和保持 Linux 通用兼容性（4.x/5.x 内核都能直接编），暂时没有往这几个方向扩。

---

## 7. 仓库地址

代码、8 套自动化测试、压测工具和更细的 Bug 复盘文档都在 GitHub 上，配好了 GitHub Actions CI，Linux / WSL 下拉下来 `cmake` 就能直接编：

- 仓库地址：[https://github.com/zhang-shiyang/PulseNet](https://github.com/zhang-shiyang/PulseNet)

如果你也在自己写 C++ 网络库或者准备把 Muduo 的思路落地一遍，欢迎提 Issue 交流，代码里有写得不合理的地方也欢迎直接指出来。
