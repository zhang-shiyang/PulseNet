#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace pulsenet {

struct MetricsSnapshot {
    uint64_t active_connections = 0;
    uint64_t total_connections = 0;
    uint64_t bytes_read = 0;
    uint64_t bytes_written = 0;
    uint64_t messages_received = 0;
    uint64_t high_water_mark_triggers = 0;
    uint64_t emfile_drops = 0;
    uint64_t inactive_timeouts = 0;
};

// 无锁可观测性指标收集器：
// 每个高频原子计数器独立占 64B 缓存行（alignas(64)），避免多核并发更新时的伪共享（False Sharing）
class Metrics {
private:
    struct alignas(64) PaddedCounter {
        std::atomic<uint64_t> value{0};
    };

    PaddedCounter _active_connections;
    PaddedCounter _total_connections;
    PaddedCounter _bytes_read;
    PaddedCounter _bytes_written;
    PaddedCounter _messages_received;
    PaddedCounter _high_water_mark_triggers;
    PaddedCounter _emfile_drops;
    PaddedCounter _inactive_timeouts;

public:
    Metrics() = default;
    Metrics(const Metrics &) = delete;
    Metrics &operator=(const Metrics &) = delete;

    void OnConnectionOpened() {
        _active_connections.value.fetch_add(1, std::memory_order_relaxed);
        _total_connections.value.fetch_add(1, std::memory_order_relaxed);
    }

    void OnConnectionClosed() {
        _active_connections.value.fetch_sub(1, std::memory_order_relaxed);
    }

    void AddBytesRead(uint64_t bytes) {
        _bytes_read.value.fetch_add(bytes, std::memory_order_relaxed);
    }

    void AddBytesWritten(uint64_t bytes) {
        _bytes_written.value.fetch_add(bytes, std::memory_order_relaxed);
    }

    void IncMessagesReceived() {
        _messages_received.value.fetch_add(1, std::memory_order_relaxed);
    }

    void IncHighWaterMarkTriggers() {
        _high_water_mark_triggers.value.fetch_add(1, std::memory_order_relaxed);
    }

    void IncEmfileDrops() {
        _emfile_drops.value.fetch_add(1, std::memory_order_relaxed);
    }

    void IncInactiveTimeouts() {
        _inactive_timeouts.value.fetch_add(1, std::memory_order_relaxed);
    }

    MetricsSnapshot Snapshot() const;
    std::string ToPrometheusText(const std::string &prefix = "pulsenet") const;
};

}  // namespace pulsenet
