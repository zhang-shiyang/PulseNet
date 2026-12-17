# PulseNet 核心架构与流程说明

本文用通俗的方式记录 `PulseNet` 的核心设计：**为什么要拆成这些模块、每个模块在干什么、以及一条请求是怎么从建立连接到断开跑完的**。

当前核心网络库位于 `include/pulsenet/` + `src/`（统一在 `namespace pulsenet` 下），上层示例位于 `examples/echo/` 和 `examples/http/`。

---

## 一、整体模型：为什么是主从 Reactor？

`PulseNet` 采用经典的 **One Loop Per Thread（每线程一个事件循环）+ 主从 Reactor** 模型：

- **主 Reactor（主线程 `EventLoop`）**：只负责监听端口、接受新连接（`Acceptor`），不干业务活，避免高并发时建连被阻塞。
- **从 Reactor（工作线程池 `LoopThreadPool`）**：每个工作线程运行自己的 `EventLoop`，负责被分配过来的所有连接的读写、业务回调与超时清理。
- **连接归属唯一线程**：一个 `Connection` 从建立到销毁，所有 IO 操作都在它所属的那一个 `EventLoop` 线程里执行，天然避免多线程同时读写同一个连接带来的加锁开销。

```mermaid
flowchart TD
    Client["客户端连接"] --> Acceptor["Acceptor (监听端口 / accept)"]
    subgraph MainThread["主线程 (Main Reactor)"]
        BaseLoop["EventLoop (_baseloop)"]
        Acceptor --> BaseLoop
        TcpServer["TcpServer (总控 & 连接表 _conns)"]
        BaseLoop --> TcpServer
    end

    TcpServer -->|"轮询分配 NextLoop()"| Pool["LoopThreadPool (工作线程池)"]

    subgraph Worker1["工作线程 1 (Sub Reactor)"]
        Loop1["EventLoop 1"]
        Poller1["Poller (epoll)"]
        Timer1["TimerWheel (时间轮)"]
        Conn1["Connection A / B ..."]
        Loop1 --- Poller1
        Loop1 --- Timer1
        Loop1 --- Conn1
    end

    subgraph Worker2["工作线程 2 (Sub Reactor)"]
        Loop2["EventLoop 2"]
        Poller2["Poller (epoll)"]
        Timer2["TimerWheel (时间轮)"]
        Conn2["Connection C / D ..."]
        Loop2 --- Poller2
        Loop2 --- Timer2
        Loop2 --- Conn2
    end

    Pool --> Loop1
    Pool --> Loop2
```

---

## 二、每个模块的定位（通俗版）

可以把整个网络库想象成**一家高并发餐厅**，每个模块各司其职、互不干扰：

### 1. 管理与接待层（对外入口）

| 模块 | 类比角色 | 核心职责 | 源码位置 |
|---|---|---|---|
| **`TcpServer`** | 店长 / 总控 | 整家店的总负责人。拉起迎宾（`Acceptor`）和服务员团队（`LoopThreadPool`），维护所有在线连接表 `_conns`，把上层注册的回调统一分发给新连接 | `include/pulsenet/net/TcpServer.h` / `src/net/TcpServer.cc` |
| **`Acceptor`** | 门口迎宾员 | 只管守在监听端口上 `accept4` 非阻塞接入新客人，拿到新 `fd` 就立刻交给 `TcpServer`；预留 `_idle_fd` 防止 `EMFILE` 导致 epoll LT 死循环 | `include/pulsenet/net/Acceptor.h` / `src/net/Acceptor.cc` |

### 2. 多线程与事件循环层（并发引擎）

| 模块 | 类比角色 | 核心职责 | 源码位置 |
|---|---|---|---|
| **`LoopThread`** | 单个服务员线程 | 创建一个独立线程，并在线程里实例化和运行一个 `EventLoop` | `include/pulsenet/net/LoopThread.h` / `src/net/LoopThread.cc` |
| **`LoopThreadPool`** | 服务员排班池 | 管理多个 `LoopThread`，新连接进来时通过 `NextLoop()` 轮询分配给某个工作线程（如果线程数为 0，则退化为单线程全交给主循环） | `include/pulsenet/net/LoopThreadPool.h` / `src/net/LoopThreadPool.cc` |
| **`EventLoop`** | 服务员的工作循环 | Reactor 的心脏。在循环里反复做三件事：① 调 `Poller` 等事件 → ② 逐个处理活跃事件 → ③ 执行其他线程塞进来的异步任务（靠 `eventfd` 唤醒阻塞中的 `epoll_wait`） | `include/pulsenet/net/EventLoop.h` / `src/net/EventLoop.cc` |
| **`Poller`** | 服务员的“眼睛” | 封装 Linux `epoll`。同时盯着成百上千个 `fd`，没动静时休眠不占 CPU，有动静时把活跃的 `Channel` 列表交出来 | `include/pulsenet/net/Poller.h` / `src/net/Poller.cc` |
| **`Channel`** | 每桌客人的“呼叫铃” | 把一个 `fd`、它监控的事件（读/写）以及就绪后的回调函数绑在一起。`Poller` 监控和分发的都是 `Channel` | `include/pulsenet/net/Channel.h` / `src/net/Channel.cc` |
| **`TimerWheel` + `TimerTask`** | 定时清桌闹钟 | 基于 `timerfd` 的 60 槽秒级时间轮。利用 `shared_ptr` 引用计数：每次连接有动静就往后面的槽位多放一份拷贝（续命）；如果超时没人续命，秒针走到槽位清空后引用计数归零，析构时自动关闭空闲连接 | `include/pulsenet/net/TimerWheel.h` / `src/net/TimerWheel.cc` |
| **`TimerQueue`** | 精准毫秒秒表 | 基于 `timerfd` + `std::set` 有序集合的毫秒级定时器，支持 `RunAfterMs`/`RunEveryMs`/`CancelTimer`（含回调内自取消），用于 RPC 请求超时、心跳与重连退避 | `include/pulsenet/net/TimerQueue.h` / `src/net/TimerQueue.cc` |
| **`Connector` + `TcpClient`** | 主动外联专员 | 非阻塞异步建连器（`EPOLLOUT` + `SO_ERROR` 检测 + 指数退避重连）与事件驱动客户端封装，配合 `LoopThread` 可直接承接上层 RPC 客户端 | `include/pulsenet/net/Connector.h`、`TcpClient.h` / `src/net/` |

### 3. 单连接封装层（干脏活累活）

| 模块 | 类比角色 | 核心职责 | 源码位置 |
|---|---|---|---|
| **`Connection`** | 每桌专属管家 | **整个库最核心的类**。管理单个连接的生命周期、状态机、输入/输出 `Buffer`、事件回调、超时刷新与协议切换（`Upgrade`） | `include/pulsenet/net/Connection.h` / `src/net/Connection.cc` |
| **`Socket`** | 底层网线插口 | 对 Linux 原生 `socket`/`bind`/`listen`/`accept`/`recv`/`send` 系统调用的薄封装 | `include/pulsenet/net/Socket.h` / `src/net/Socket.cc` |

### 4. 基础工具层（与网络解耦）

| 模块 | 类比角色 | 核心职责 | 源码位置 |
|---|---|---|---|
| **`Buffer`** | 收发暂存篮子 | 解决 TCP 粘包/半包和内核写缓冲满的问题。读到的数据先攒在输入 `Buffer` 里，凑够完整消息再给业务；发不完的数据暂存输出 `Buffer`，等可写再发 | `include/pulsenet/base/Buffer.h` / `src/base/Buffer.cc` |
| **`Any`** | 万能记事本 | 类型擦除容器，挂在 `Connection` 上存协议上下文（如 HTTP 的 `HttpContext` 解析进度）。让底层网络库完全不用关心上层是什么协议 | `include/pulsenet/base/Any.h` |
| **日志宏 + `IgnoreSigPipe`** | 监控日志 + 防崩护身符 | `PULSENET_INF_LOG`/`PULSENET_DBG_LOG`/`PULSENET_ERR_LOG` 打印运行日志；静态对象 `IgnoreSigPipe` 在程序启动时忽略 `SIGPIPE`，防止往已断开连接写数据时进程崩溃 | `include/pulsenet/base/Log.h` / `src/net/TcpServer.cc` |

---

## 三、核心流程：一条请求是怎么跑完的？

### 1. 完整时序图（建连 → 收包 → 回包 → 断开）

```mermaid
sequenceDiagram
    participant C as 客户端
    participant A as Acceptor (主线程)
    participant S as TcpServer (主线程)
    participant L as 从属 EventLoop
    participant Conn as Connection
    participant App as 上层业务 (Echo/HTTP/RPC)

    Note over C,A: 1. 建立连接
    C->>A: TCP 三次握手
    A->>S: accept 拿到 newfd，回调 NewConnection(fd)
    S->>L: NextLoop() 选中工作线程，创建 Connection 并登记到 _conns
    S->>Conn: EnableInactiveRelease() + Established()
    Conn->>L: 注册 EPOLLIN 读事件监控
    Conn->>App: 触发 OnConnected 回调（如初始化 HttpContext）

    Note over C,App: 2. 接收数据与业务处理
    C->>Conn: 发送请求字节流
    L->>Conn: Poller 通知 EPOLLIN -> HandleRead()
    Conn->>Conn: Socket 读入 _in_buffer + 刷新 TimerWheel 活跃度
    Conn->>App: 触发 OnMessage(conn, &_in_buffer)
    App->>App: 拆包、解析协议、执行业务逻辑

    Note over C,App: 3. 发送响应
    App->>Conn: 调用 conn->Send(data, len)
    Conn->>L: 写入 _out_buffer，开启 EPOLLOUT 写事件监控
    L->>Conn: Poller 通知 EPOLLOUT -> HandleWrite()
    Conn->>C: Socket 发送数据，发完后关闭 EPOLLOUT

    Note over C,S: 4. 断开与资源回收
    C->>Conn: 关闭连接（或 TimerWheel 超时触发）
    Conn->>L: Release() 投递异步释放任务 ReleaseInLoop()
    Conn->>L: 从 Poller 移除 Channel、关闭 Socket、取消定时器
    Conn->>App: 触发 OnClosed 回调
    Conn->>S: 回调 RemoveConnection() 从 _conns 移除，引用计数归零析构
```

### 2. 单次 `EventLoop::Start()` 循环三步走

```mermaid
flowchart LR
    Step1["1. 事件监控\nPoller::Poll()\nepoll_wait 阻塞等待"] --> Step2["2. 事件处理\n遍历活跃 Channel\nchannel->HandleEvent()"]
    Step2 --> Step3["3. 执行任务队列\nRunAllTask()\n处理跨线程投递 & 延迟释放任务"]
    Step3 --> Step1
```

> **为什么第 3 步要把释放任务放进任务队列延迟执行？**
> 假设本次 `epoll_wait` 同时返回了 5 个活跃连接，如果处理第 1 个（比如定时器事件）时直接把第 3 个连接 `delete` 了，后面循环遍历到第 3 个 `Channel` 时就会访问已释放内存导致崩溃。把 `ReleaseInLoop` 塞进 `_tasks` 队列，等本轮所有就绪事件都安全处理完再统一释放，就能规避这个问题。

---

## 四、Connection 连接状态机

每个 `Connection` 在生命周期内会经历 4 个状态：

```mermaid
stateDiagram-v2
    [*] --> CONNECTING: Acceptor 接到新连接，构造 Connection
    CONNECTING --> CONNECTED: EstablishedInLoop() 启动读监控
    CONNECTED --> DISCONNECTING: ShutdownInLoop() 业务主动半关闭或读出错
    CONNECTED --> DISCONNECTED: HandleClose / HandleError / 超时触发 ReleaseInLoop()
    DISCONNECTING --> DISCONNECTED: _out_buffer 数据全部发完后触发 ReleaseInLoop()
    DISCONNECTED --> [*]: 从 TcpServer::_conns 移除，shared_ptr 归零析构
```

---

## 五、分层与复用关系

```mermaid
flowchart BT
    Base["基础工具层\nLog / Buffer / Any"] --> Net["Reactor 网络核心层\nSocket / Channel / Poller / TimerWheel\nEventLoop / LoopThreadPool / Connection / Acceptor / TcpServer"]
    Net --> Echo["上层应用：examples/echo"]
    Net --> Http["上层应用：examples/http"]
    Net --> Rpc["未来对接：外部 RPC 项目"]
```

- **底层 `libpulsenet.a`（`include/pulsenet/` + `src/`）** 只负责把字节流高效、并发地收进来和发出去。
- **上层应用（Echo / HTTP / 未来的 RPC）** 只需要设置 `Connected` / `Message` / `Closed` 回调，在 `Message` 回调里按自己的协议从 `Buffer` 拆包即可。
