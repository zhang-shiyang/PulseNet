# PulseNet 核心 Bug 修复与踩坑记录

本文按“**问题现象与风险 → 根因分析 → 修复方案**”的格式，记录在改造 `PulseNet` 过程中发现并修复的真实底层 Bug，方便复盘与面试讲解。

---

## 一、核心网络层 P0 Bug 修复

### 1. `Socket::CreateServer` 端口复用设置顺序错误
- **文件**：`src/net/Socket.cc`
- **现象与风险**：服务端退出或重启时，如果端口上仍有处于 `TIME_WAIT` 状态的连接，重启会直接 `bind()` 失败（`Address already in use`）。
- **根因**：原代码中 `ReuseAddress()`（设置 `SO_REUSEADDR` / `SO_REUSEPORT`）被放在了 `Bind()` 和 `Listen()` **之后**。Linux 规定这两个套接字选项必须在 `bind()` 之前设置才会生效。
- **修复**：调整 `Socket::CreateServer()` 执行顺序为 `Create()` → `ReuseAddress()` → `NonBlock()` → `Bind()` → `Listen()`。

---

### 2. `Socket::Recv` 漏判对端正常关闭（FIN）
- **文件**：`src/net/Socket.cc`
- **现象与风险**：客户端主动正常关闭连接后，服务端可能无法触发关闭流程，残留僵尸/死连接，直到空闲超时才被清理。
- **根因**：`recv()` 返回 `0` 表示对端优雅关闭（收到 FIN），此时内核**不会**修改 `errno`。原代码把 `ret <= 0` 合并在一起并检查 `errno == EAGAIN || errno == EINTR`，如果之前 `errno` 恰好残留了 `EAGAIN` 或 `EINTR`，就会把 `ret == 0` 误判为“暂时无数据”返回 `0`。
- **修复**：将 `if (ret == 0) return -1;` 单独前置判断，只有 `ret < 0` 时才检查 `EAGAIN` / `EWOULDBLOCK` / `EINTR`。

---

### 3. `Acceptor` 构造初始化顺序未定义行为 + 阻塞 `accept`
- **文件**：`include/pulsenet/net/Socket.h`、`src/net/Socket.cc`、`include/pulsenet/net/Acceptor.h`、`src/net/Acceptor.cc`
- **现象与风险**：
  1. 原 `Acceptor` 构造函数在初始化列表 `_socket(CreateServer(port))` 中，调用成员函数去操作**尚未构造完成的 `_socket`**，属于未定义行为（UB）。
  2. 监听套接字默认是阻塞的，`Accept()` 返回的新连接 fd 也没有设置非阻塞和 `CLOEXEC`；高并发瞬间涌入多个连接时，单次 `accept` 只取一个连接。
- **修复**：
  1. 给 `Socket` 增加 `ReleaseFd()` 转移所有权，改用静态函数 `Acceptor::CreateListenSocket(port)` 创建好非阻塞监听 fd 后再构造 `_socket`。
  2. `Socket::Accept()` 改用 `accept4(_sockfd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)`，`Acceptor::HandleRead()` 改为循环 `accept` 直到返回 `-1`（`EAGAIN`）。

---

### 4. `Connection` 跨线程悬空 `this`（UAF）、定时器循环引用与重复释放
- **文件**：`include/pulsenet/net/Connection.h`、`src/net/Connection.cc`、`src/net/TcpServer.cc`
- **现象与风险**：高并发多线程场景下可能出现 Use-After-Free 崩溃、连接对象无法析构（内存泄漏）或关闭回调被重复触发。
- **根因**：
  1. `Established()`、`Send()`、`Shutdown()`、`Release()`、`EnableInactiveRelease()` 等方法向 `EventLoop` 投递任务时都绑定了裸指针 `this`。当连接被释放销毁后，事件队列里残留的异步任务再执行就会访问悬空指针。
  2. `ReleaseInLoop()` 没有幂等判断，当 `HandleError`、`HandleClose` 与超时定时器并发触发时，可能重复执行关闭逻辑与用户回调。
  3. `_status` 非原子变量，外部线程调用 `Connected()` 存在数据竞争。
  4. `TcpServer::NewConnection()` 先调用 `conn->Established()` 再插入 `_conns`，极端时序下工作线程瞬间断开回调 `RemoveConnection()` 时可能找不到该连接。
- **修复**：
  1. 所有跨线程投递给 `EventLoop` 的 lambda 统一捕获 `ConnectionPtr self = shared_from_this()`；事件处理回调（`HandleRead`/`HandleWrite`/`HandleClose`/`HandleEvent`）内部也用 `guard = shared_from_this()` 保活。
  2. 定时器回调捕获 `std::weak_ptr<Connection>`，触发时先 `lock()` 再调用 `Release()`，既防止悬空 `this` 又避免与 `TimerWheel` 产生循环引用。
  3. `ReleaseInLoop()` 开头增加 `if (_status == DISCONNECTED) return;` 幂等保护，`_status` 改为 `std::atomic<ConnStatus>`。
  4. `TcpServer::NewConnection()` 改为先插入 `_conns` 再调用 `conn->Established()`。

---

### 5. `TimerWheel` 刷新空指针与超时越界保护
- **文件**：`src/net/TimerWheel.cc`
- **现象与风险**：当定时任务已被释放但 `_timers` 中条目尚未清理时，`TimerRefreshInLoop` 对 `weak_ptr::lock()` 返回的空指针直接解引用会触发段错误（Segfault）；传入 `delay == 0` 或 `delay >= _capacity`（60 秒）时会导致槽位计算回绕误触发。
- **修复**：`TimerRefreshInLoop` 中对 `pt = it->second.lock()` 判空，为空则清理失效条目并返回；`TimerAddInLoop` 对 `delay` 做 `[1, _capacity - 1]` 边界钳制（更长或毫秒级定时将在后续通过 `TimerQueue` 支持）。

---

### 6. `LoopThread` 析构触发 `std::terminate()` 与 `EventLoop` 资源/fd 泄漏
- **文件**：`EventLoop.h/.cc`、`LoopThread.h/.cc`、`LoopThreadPool.h/.cc`、`Poller.h/.cc`、`TimerWheel.h/.cc`、`Acceptor.h/.cc`、`TcpServer.h/.cc`
- **现象与风险**：
  1. `LoopThread` 持有 `std::thread` 但无析构函数，对象销毁时因线程仍处于 `joinable` 状态直接触发 `std::terminate()` 崩溃；
  2. `EventLoop::Start()` 为 `while (1)` 死循环且阻塞在 `epoll_wait`，无法主动停机；
  3. `Poller`/`EventLoop`/`TimerWheel` 未关闭 `epfd`/`eventfd`/`timerfd`，动态创建销毁客户端会持续泄漏 fd 和内存；
  4. 析构顺序不当会导致 `Channel` 注销时访问已关闭的 `epfd`，或 `TimerWheel` 析构时误触发未到期任务回调。
- **修复**：
  1. `EventLoop` 增加 `std::atomic<bool> _quit` 和 `Stop()`（跨线程时写 `eventfd` 唤醒 `epoll_wait`）；
  2. 严格控制成员声明顺序（`EventLoop` 中 `_poller` 先于 `_event_channel`/`_timer_wheel`；`TcpServer` 中 `_baseloop` 先于 `_acceptor`/`_pool`/`_conns`），确保按“业务连接 → 工作线程 → 定时器/Channel 注销 → 关闭 `epfd`”的逆序安全析构；
  3. `TimerWheel::~TimerWheel()` 析构前先取消全部待执行任务再关闭 `timerfd`；`LoopThread::~LoopThread()` 自动 `Stop()` 并 `join()`；`LoopThreadPool` 改用 `std::unique_ptr` 管理线程。

---

## 验证记录
- **编译环境**：WSL 2 (`Ubuntu-22.04`)，`g++ 11.4.0` + `CMake 3.22.1`，`-Wall -Wextra` 下 `libpulsenet.a` 0 错误 0 警告通过。
- **冒烟与自动化验证**：
  - `echo_server` 连续两次立即启停同一端口 `8500` 并完成收发（验证 `SO_REUSEADDR` 修复生效）；
  - `http_server` 正常处理 `GET /hello` 返回 `200 OK`；
  - `test_graceful_shutdown` 通过：20 轮 `LoopThread` 启停与 `TcpServer` 优雅停机实测均满足 `fd_before=4 == fd_after=4`（零崩溃、零 fd 泄漏）。
