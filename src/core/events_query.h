#ifndef PM_TINY_EVENTS_QUERY_H
#define PM_TINY_EVENTS_QUERY_H

#include "frame_stream.hpp"
#include "lifecycle_event.h"

#include <cstdint>
#include <string>

namespace pm_tiny {

void append_events_query_request(frame_t &frame, const std::string &name,
                                 std::int32_t limit, bool has_cursor,
                                 std::uint64_t after);
frame_ptr_t make_events_query_response(const lifecycle_event_log &log,
                                       iframe_stream &request);

} // namespace pm_tiny

#endif // PM_TINY_EVENTS_QUERY_H
