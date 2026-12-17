# PulseNet

一个用 C++11 写的 Reactor 网络库（`namespace pulsenet`）。主线程负责接受连接，每个工作线程跑自己的事件循环，业务通过回调处理已读入缓冲区的数据。Echo 和 HTTP 是建在这套库上的两个示例。

代码依赖 Linux 的 `epoll`、`eventfd`、`timerfd`，在 Linux 上使用 `CMake` + `g++` 编译。

> 文档导航：[架构与流程图](docs/architecture.md) · [核心 Bug 复盘](docs/bugfix-log.md) · [改造留痕与路线图](docs/changelog.md) · [性能压测报告](docs/benchmark.md)

## 目录结构

```text
PulseNet/
├── CMakeLists.txt
├── docs/
│   └── architecture.md         # 模块定位与架构流程图
├── include/pulsenet/
│   ├── base/                   # 基础工具：Log.h / Any.h / Buffer.h
│   └── net/                    # Reactor 核心：Socket / Channel / Poller / TimerWheel / TimerQueue /
│                               # EventLoop / LoopThread / LoopThreadPool /
│                               # Connection / Acceptor / TcpServer / Connector / TcpClient / Server.h
├── src/
│   ├── base/                   # Buffer.cc
│   └── net/                    # 核心网络层 .cc 实现
├── examples/
│   ├── echo/                   # 回显服务器示例，端口 8500
│   └── http/                   # HTTP 服务器示例，端口 8085（含 wwwroot/）
└── test/                       # client1.cpp–client6.cpp 手工测试客户端
```

## 编译和运行

在 Linux 环境下使用 CMake 统一构建：

```bash
cmake -S . -B build
cmake --build build -j
```

构建产物位于 `build/` 目录（包含静态库 `libpulsenet.a` 及所有可执行文件）：

- **Echo 服务**（监听 `8500`）：
  ```bash
  ./build/echo_server
  ```
- **HTTP 服务**（监听 `8085`，在 `examples/http` 目录下运行以找到 `./wwwroot/`）：
  ```bash
  cd examples/http
  ../../build/http_server
  ```
- **手工测试客户端**（先启动 `http_server`）：
  | 程序 | 在测什么 |
  |---|---|
  | `./build/client1` | 长连接，每隔 3 秒发一次请求 |
  | `./build/client2` | 发完一次后不再通信，等待服务器超时关闭 |
  | `./build/client3` | `Content-Length` 大于实际正文，请求不完整 |
  | `./build/client4` | 多个连接同时发送，观察业务耗时对其他连接的影响 |
  | `./build/client5` | 一次发送多条完整请求 |
  | `./build/client6` | 用 PUT 上传文件（运行前需在当前目录准备 `hello.txt`） |

## 写一个自己的服务

包含聚合头文件 `pulsenet/net/Server.h` 并链接 `pulsenet`：

```cpp
#include "pulsenet/net/Server.h"

void OnMessage(const pulsenet::ConnectionPtr &conn, pulsenet::Buffer *buf) {
    conn->Send(buf->ReadPosition(), buf->ReadableSize());
    buf->MoveReadOffset(buf->ReadableSize());
}

int main() {
    pulsenet::TcpServer server(8500);
    server.SetThreadCount(2);
    server.EnableInactiveRelease(10);
    server.SetMessageCallback(OnMessage);
    server.Start();
}
```
