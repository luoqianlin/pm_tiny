#ifndef PM_TINY_LIFECYCLE_EVENT_H
#define PM_TINY_LIFECYCLE_EVENT_H

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "frame_stream.hpp"

namespace pm_tiny {

enum class lifecycle_event_kind : std::int32_t {
    start = 1,
    ready = 2,
    exit = 3,
    restart_scheduled = 4,
    restart_suppressed = 5,
    heartbeat_timeout = 6,
    start_timeout = 7,
    memory_breach = 8,
    memory_limit_oom = 9,
    stop = 10,
    delete_prog = 11,
    config_applied = 12,
};

const char *lifecycle_event_kind_name(lifecycle_event_kind kind);
bool parse_lifecycle_event_kind(const std::string &name, lifecycle_event_kind &kind);
std::string lifecycle_event_json_escape(const std::string &text);

struct lifecycle_event {
    std::uint64_t event_id = 0;
    std::int64_t time_unix_ms = 0;
    lifecycle_event_kind kind = lifecycle_event_kind::start;
    std::string name;
    std::uint64_t generation = 0;
    std::int32_t code = 0;        // exit code or signal number
    std::string detail;           // short reason text, e.g. "exited", "signaled", "oom_kill"
    std::int64_t value_kib = -1;  // memory events: RSS or threshold in KiB
    std::int64_t uptime_ms = -1;
    std::int32_t restart_count = -1;
    bool core_dumped = false;
};

// Serialize one event as a single JSON line (no trailing newline).
std::string lifecycle_event_to_jsonl(const lifecycle_event &event);

// Binary frame serialization used by the `events` control command.
void append_lifecycle_event(frame_t &frame, const lifecycle_event &event);
lifecycle_event read_lifecycle_event(iframe_stream &stream);
void append_lifecycle_event_v2(frame_t &frame, const lifecycle_event &event);
lifecycle_event read_lifecycle_event_v2(iframe_stream &stream);

// Bounded in-memory lifecycle event ring with optional line-based persistence.
// When the ring is full the oldest event is dropped and counted. The line sink
// (when set) receives one JSON line per recorded event, newest last.
class lifecycle_event_log {
public:
    static constexpr std::size_t default_capacity = 1024;

    explicit lifecycle_event_log(std::size_t capacity = default_capacity);

    void set_line_sink(std::function<bool(const std::string &, std::string &)> sink);
    void record(lifecycle_event event);
    // Mark persistence unavailable before a sink can be installed (for example, initial open failure).
    void mark_persistence_failure(const std::string &error);
    // Return up to `limit` most recent events (chronological order, newest
    // last). An empty name matches every program.
    std::vector<lifecycle_event> query(const std::string &name, std::size_t limit) const;
    // Return events after an exclusive event_id cursor in chronological order.
    std::vector<lifecycle_event> query_after(const std::string &name,
                                             std::uint64_t after,
                                             std::size_t limit) const;
    std::uint64_t dropped_count() const { return dropped_; }
    std::uint64_t oldest_event_id() const { return events_.empty() ? 0 : events_.front().event_id; }
    std::uint64_t latest_event_id() const { return events_.empty() ? 0 : events_.back().event_id; }
    std::uint64_t last_dropped_event_id() const { return last_dropped_event_id_; }
    std::size_t size() const { return events_.size(); }
    bool persistence_degraded() const { return persistence_degraded_; }
    const std::string &persistence_error() const { return persistence_error_; }
    std::uint64_t persistence_failure_count() const { return persistence_failures_; }

private:
    std::deque<lifecycle_event> events_;
    std::size_t capacity_;
    std::uint64_t dropped_ = 0;
    std::uint64_t last_dropped_event_id_ = 0;
    std::function<bool(const std::string &, std::string &)> sink_;
    bool persistence_degraded_ = false;
    std::string persistence_error_;
    std::uint64_t persistence_failures_ = 0;
    std::uint64_t next_event_id_ = 0;
};

} // namespace pm_tiny

#endif //PM_TINY_LIFECYCLE_EVENT_H
