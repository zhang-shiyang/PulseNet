cmake_minimum_required(VERSION 3.10)
project(PulseNet LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra)

find_package(Threads REQUIRED)

# PulseNet 核心 Reactor 网络库
add_library(pulsenet STATIC
    src/base/AsyncLogger.cc
    src/base/Buffer.cc
    src/base/Metrics.cc
    src/net/Socket.cc
    src/net/Channel.cc
    src/net/Poller.cc
    src/net/TimerWheel.cc
    src/net/TimerQueue.cc
    src/net/EventLoop.cc
    src/net/LoopThread.cc
    src/net/LoopThreadPool.cc
    src/net/Connection.cc
    src/net/Acceptor.cc
    src/net/TcpServer.cc
    src/net/Connector.cc
    src/net/TcpClient.cc
)
target_include_directories(pulsenet PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(pulsenet PUBLIC Threads::Threads)

# 示例服务
option(PULSENET_BUILD_EXAMPLES "Build PulseNet example servers" ON)
if(PULSENET_BUILD_EXAMPLES)
    add_executable(echo_server examples/echo/main.cc)
    target_link_libraries(echo_server PRIVATE pulsenet)

    add_executable(http_server examples/http/main.cc)
    target_link_libraries(http_server PRIVATE pulsenet)
endif()

# 手工测试客户端、单元测试与压测工具
option(PULSENET_BUILD_TESTS "Build PulseNet tests and benchmarks" ON)
if(PULSENET_BUILD_TESTS)
    foreach(idx RANGE 1 6)
        add_executable(client${idx} test/client${idx}.cpp)
        target_link_libraries(client${idx} PRIVATE pulsenet)
    endforeach()

    add_executable(test_graceful_shutdown test/test_graceful_shutdown.cpp)
    target_link_libraries(test_graceful_shutdown PRIVATE pulsenet)

    add_executable(test_timer_and_client test/test_timer_and_client.cpp)
    target_link_libraries(test_timer_and_client PRIVATE pulsenet)

    add_executable(test_stage4_perf test/test_stage4_perf.cpp)
    target_link_libraries(test_stage4_perf PRIVATE pulsenet)

    add_executable(bench_pulsenet test/bench_pulsenet.cpp)
    target_link_libraries(bench_pulsenet PRIVATE pulsenet)

    add_executable(test_muduo_features test/test_muduo_features.cpp)
    target_link_libraries(test_muduo_features PRIVATE pulsenet)

    add_executable(test_metrics_and_drain test/test_metrics_and_drain.cpp)
    target_link_libraries(test_metrics_and_drain PRIVATE pulsenet)

    add_executable(test_multi_acceptor test/test_multi_acceptor.cpp)
    target_link_libraries(test_multi_acceptor PRIVATE pulsenet)

    add_executable(test_async_logger test/test_async_logger.cpp)
    target_link_libraries(test_async_logger PRIVATE pulsenet)

    add_executable(test_concurrency_audit test/test_concurrency_audit.cpp)
    target_link_libraries(test_concurrency_audit PRIVATE pulsenet)
endif()
