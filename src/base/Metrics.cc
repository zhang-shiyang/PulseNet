#include "pulsenet/base/Metrics.h"

#include <sstream>

namespace pulsenet {

MetricsSnapshot Metrics::Snapshot() const {
    MetricsSnapshot s;
    s.active_connections = _active_connections.value.load(std::memory_order_relaxed);
    s.total_connections = _total_connections.value.load(std::memory_order_relaxed);
    s.bytes_read = _bytes_read.value.load(std::memory_order_relaxed);
    s.bytes_written = _bytes_written.value.load(std::memory_order_relaxed);
    s.messages_received = _messages_received.value.load(std::memory_order_relaxed);
    s.high_water_mark_triggers = _high_water_mark_triggers.value.load(std::memory_order_relaxed);
    s.emfile_drops = _emfile_drops.value.load(std::memory_order_relaxed);
    s.inactive_timeouts = _inactive_timeouts.value.load(std::memory_order_relaxed);
    return s;
}

std::string Metrics::ToPrometheusText(const std::string &prefix) const {
    MetricsSnapshot s = Snapshot();
    std::ostringstream os;
    os << "# TYPE " << prefix << "_active_connections gauge\n"
       << prefix << "_active_connections " << s.active_connections << "\n"
       << "# TYPE " << prefix << "_connections_total counter\n"
       << prefix << "_connections_total " << s.total_connections << "\n"
       << "# TYPE " << prefix << "_bytes_read_total counter\n"
       << prefix << "_bytes_read_total " << s.bytes_read << "\n"
       << "# TYPE " << prefix << "_bytes_written_total counter\n"
       << prefix << "_bytes_written_total " << s.bytes_written << "\n"
       << "# TYPE " << prefix << "_messages_received_total counter\n"
       << prefix << "_messages_received_total " << s.messages_received << "\n"
       << "# TYPE " << prefix << "_high_water_mark_triggers_total counter\n"
       << prefix << "_high_water_mark_triggers_total " << s.high_water_mark_triggers << "\n"
       << "# TYPE " << prefix << "_emfile_drops_total counter\n"
       << prefix << "_emfile_drops_total " << s.emfile_drops << "\n"
       << "# TYPE " << prefix << "_inactive_timeouts_total counter\n"
       << prefix << "_inactive_timeouts_total " << s.inactive_timeouts << "\n";
    return os.str();
}

}  // namespace pulsenet
