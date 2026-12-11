#include "events_query.h"

#include <exception>
#include <memory>
#include <string>

namespace pm_tiny {

void append_events_query_request(frame_t &frame, const std::string &name,
                                 std::int32_t limit, bool has_cursor,
                                 std::uint64_t after) {
    fappend_value(frame, name);
    fappend_value(frame, limit);
    fappend_value(frame, after);
    if (!has_cursor) fappend_value<std::uint8_t>(frame, 0);
}

frame_ptr_t make_events_query_response(const lifecycle_event_log &log,
                                       iframe_stream &request) {
    std::string name;
    std::int32_t limit = 0;
    std::uint8_t has_cursor = 1;
    std::uint64_t after = 0;
    std::string error;
    try {
        request >> name >> limit >> after;
        if (request.remaining_size() != 0) request >> has_cursor;
        if (request.remaining_size() != 0 || has_cursor > 1 || (!has_cursor && after != 0))
            error = "invalid events cursor request";
        else if (limit < 0)
            error = "events limit must be nonnegative";
    } catch (const std::exception &) {
        error = "invalid events cursor request";
    }

    auto frame = std::make_unique<frame_t>();
    fappend_value<std::int32_t>(*frame, error.empty() ? 0 : -1);
    fappend_value(*frame, error.empty() ? "success" : error);
    if (!error.empty()) return frame;

    const auto events = has_cursor ? log.query_after(name, after, static_cast<std::size_t>(limit))
                                   : log.query(name, static_cast<std::size_t>(limit));
    fappend_value(*frame, log.dropped_count());
    fappend_value(*frame, log.oldest_event_id());
    fappend_value(*frame, log.latest_event_id());
    fappend_value<std::int32_t>(*frame, static_cast<std::int32_t>(events.size()));
    for (const auto &event : events) {
        append_lifecycle_event_v2(*frame, event);
        if (frame->size() >= protocol_v3_max_payload) throw std::length_error(control_response_too_large);
    }
    fappend_value<std::uint8_t>(*frame, has_cursor && after < log.last_dropped_event_id() ? 1 : 0);
    return frame;
}

} // namespace pm_tiny
