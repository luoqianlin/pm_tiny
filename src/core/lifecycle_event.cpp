#include "lifecycle_event.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace pm_tiny {

constexpr std::size_t lifecycle_event_log::default_capacity;

const char *lifecycle_event_kind_name(lifecycle_event_kind kind) {
    switch (kind) {
        case lifecycle_event_kind::start: return "start";
        case lifecycle_event_kind::ready: return "ready";
        case lifecycle_event_kind::exit: return "exit";
        case lifecycle_event_kind::restart_scheduled: return "restart_scheduled";
        case lifecycle_event_kind::restart_suppressed: return "restart_suppressed";
        case lifecycle_event_kind::heartbeat_timeout: return "heartbeat_timeout";
        case lifecycle_event_kind::start_timeout: return "start_timeout";
        case lifecycle_event_kind::memory_breach: return "memory_breach";
        case lifecycle_event_kind::memory_limit_oom: return "memory_limit_oom";
        case lifecycle_event_kind::stop: return "stop";
        case lifecycle_event_kind::delete_prog: return "delete";
        case lifecycle_event_kind::config_applied: return "config_applied";
    }
    return "unknown";
}

bool parse_lifecycle_event_kind(const std::string &name, lifecycle_event_kind &kind) {
    for (int value = static_cast<int>(lifecycle_event_kind::start);
         value <= static_cast<int>(lifecycle_event_kind::config_applied); ++value) {
        const auto candidate = static_cast<lifecycle_event_kind>(value);
        if (name == lifecycle_event_kind_name(candidate)) {
            kind = candidate;
            return true;
        }
    }
    return false;
}

std::string lifecycle_event_json_escape(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    out += buffer;
                } else {
                    out += ch;
                }
        }
    }
    return out;
}

std::string lifecycle_event_to_jsonl(const lifecycle_event &event) {
    std::ostringstream out;
    out << "{\"event_id\":" << event.event_id
        << ",\"ts_ms\":" << event.time_unix_ms
        << ",\"event\":\"" << lifecycle_event_kind_name(event.kind) << "\""
        << ",\"name\":\"" << lifecycle_event_json_escape(event.name) << "\""
        << ",\"generation\":" << event.generation;
    if (event.kind == lifecycle_event_kind::exit ||
        event.kind == lifecycle_event_kind::memory_limit_oom) {
        out << ",\"code\":" << event.code
            << ",\"core_dumped\":" << (event.core_dumped ? "true" : "false");
        if (event.uptime_ms >= 0) out << ",\"uptime_ms\":" << event.uptime_ms;
        if (event.restart_count >= 0) out << ",\"restart_count\":" << event.restart_count;
    }
    if (event.kind == lifecycle_event_kind::restart_scheduled ||
        event.kind == lifecycle_event_kind::memory_breach ||
        event.kind == lifecycle_event_kind::memory_limit_oom) {
        if (event.value_kib >= 0) out << ",\"value_kib\":" << event.value_kib;
    }
    if (!event.detail.empty()) out << ",\"detail\":\"" << lifecycle_event_json_escape(event.detail) << "\"";
    out << "}";
    return out.str();
}

lifecycle_event_log::lifecycle_event_log(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity) {}

void lifecycle_event_log::set_line_sink(std::function<bool(const std::string &, std::string &)> sink) {
    sink_ = std::move(sink);
}

void lifecycle_event_log::mark_persistence_failure(const std::string &error) {
    persistence_degraded_ = true;
    persistence_error_ = error.empty() ? "event sink unavailable" : error;
    ++persistence_failures_;
}

void lifecycle_event_log::record(lifecycle_event event) {
    const std::uint64_t timestamp_id = event.time_unix_ms > 0
        ? static_cast<std::uint64_t>(event.time_unix_ms) * 1000U : 0U;
    if (timestamp_id > next_event_id_) next_event_id_ = timestamp_id;
    else {
        if (next_event_id_ == UINT64_MAX) throw std::overflow_error("lifecycle event id exhausted");
        ++next_event_id_;
    }
    event.event_id = next_event_id_;
    if (events_.size() >= capacity_) {
        last_dropped_event_id_ = events_.front().event_id;
        events_.pop_front();
        ++dropped_;
    }
    events_.push_back(event);
    if (sink_) {
        std::string error;
        if (!sink_(lifecycle_event_to_jsonl(event), error)) {
            persistence_degraded_ = true;
            persistence_error_ = error.empty() ? "event sink failed" : std::move(error);
            ++persistence_failures_;
        } else if (persistence_degraded_) {
            persistence_degraded_ = false;
            persistence_error_.clear();
        }
    }
}

std::vector<lifecycle_event> lifecycle_event_log::query(const std::string &name,
                                                        std::size_t limit) const {
    std::vector<lifecycle_event> result;
    if (limit == 0) return result;
    for (auto iter = events_.rbegin(); iter != events_.rend() && result.size() < limit; ++iter) {
        if (!name.empty() && iter->name != name) continue;
        result.push_back(*iter);
    }
    std::reverse(result.begin(), result.end());
    return result;
}

std::vector<lifecycle_event> lifecycle_event_log::query_after(const std::string &name,
                                                               std::uint64_t after,
                                                               std::size_t limit) const {
    std::vector<lifecycle_event> result;
    if (limit == 0) return result;
    for (const auto &event : events_) {
        if (event.event_id <= after || (!name.empty() && event.name != name)) continue;
        result.push_back(event);
        if (result.size() == limit) break;
    }
    return result;
}

void append_lifecycle_event(frame_t &frame, const lifecycle_event &event) {
    fappend_value<std::int64_t>(frame, event.time_unix_ms);
    fappend_value<std::int32_t>(frame, static_cast<std::int32_t>(event.kind));
    fappend_value(frame, event.name);
    fappend_value<std::uint64_t>(frame, event.generation);
    fappend_value<std::int32_t>(frame, event.code);
    fappend_value(frame, event.detail);
    fappend_value<std::int64_t>(frame, event.value_kib);
    fappend_value<std::int64_t>(frame, event.uptime_ms);
    fappend_value<std::int32_t>(frame, event.restart_count);
    fappend_value<std::int32_t>(frame, event.core_dumped ? 1 : 0);
    if (frame.size() > protocol_v3_max_payload) throw std::length_error(control_response_too_large);
}

lifecycle_event read_lifecycle_event(iframe_stream &stream) {
    lifecycle_event event;
    std::int32_t kind = 0;
    std::int32_t core_dumped = 0;
    stream >> event.time_unix_ms >> kind >> event.name >> event.generation >> event.code
           >> event.detail >> event.value_kib >> event.uptime_ms >> event.restart_count >> core_dumped;
    if (kind < static_cast<std::int32_t>(lifecycle_event_kind::start) ||
        kind > static_cast<std::int32_t>(lifecycle_event_kind::config_applied))
        throw std::runtime_error("invalid lifecycle event kind");
    event.kind = static_cast<lifecycle_event_kind>(kind);
    event.core_dumped = core_dumped != 0;
    return event;
}

void append_lifecycle_event_v2(frame_t &frame, const lifecycle_event &event) {
    fappend_value<std::uint64_t>(frame, event.event_id);
    append_lifecycle_event(frame, event);
}

lifecycle_event read_lifecycle_event_v2(iframe_stream &stream) {
    std::uint64_t id = 0;
    stream >> id;
    auto event = read_lifecycle_event(stream);
    event.event_id = id;
    return event;
}

} // namespace pm_tiny
