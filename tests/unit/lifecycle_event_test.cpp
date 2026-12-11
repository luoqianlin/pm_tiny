#include "lifecycle_event.h"
#include "events_query.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
void expect(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << std::endl;
        std::abort();
    }
}

pm_tiny::lifecycle_event make_event(std::int64_t ts, pm_tiny::lifecycle_event_kind kind,
                                    const std::string &name) {
    pm_tiny::lifecycle_event event;
    event.time_unix_ms = ts;
    event.kind = kind;
    event.name = name;
    return event;
}
}

int main() {
    // Event kind name round-trip.
    for (int value = 1; value <= 12; ++value) {
        const auto kind = static_cast<pm_tiny::lifecycle_event_kind>(value);
        pm_tiny::lifecycle_event_kind parsed;
        expect(pm_tiny::parse_lifecycle_event_kind(pm_tiny::lifecycle_event_kind_name(kind), parsed) &&
               parsed == kind, "event kind name should round-trip");
    }
    pm_tiny::lifecycle_event_kind parsed;
    expect(!pm_tiny::parse_lifecycle_event_kind("nope", parsed), "unknown kind should not parse");

    // Ring capacity and drop counting.
    pm_tiny::lifecycle_event_log log(3);
    std::vector<std::string> lines;
    log.set_line_sink([&lines](const std::string &line, std::string &) {
        lines.push_back(line);
        return true;
    });
    for (int i = 0; i < 5; ++i) {
        log.record(make_event(i, pm_tiny::lifecycle_event_kind::exit, "app"));
    }
    expect(log.size() == 3, "ring should stay bounded");
    expect(log.dropped_count() == 2, "dropped events should be counted");
    expect(lines.size() == 5, "sink should observe every recorded event");

    const auto all = log.query("", 100);
    expect(all.size() == 3, "query without filter should return the ring contents");
    expect(all.front().time_unix_ms == 2 && all.back().time_unix_ms == 4,
           "query should keep chronological order with newest last");
    expect(all.front().event_id == 2000 && all.back().event_id == 4000,
           "event ids should increase monotonically");
    const auto after_cursor = log.query_after("", 2000, 10);
    expect(after_cursor.size() == 2 && after_cursor.front().event_id == 3000 &&
           after_cursor.back().event_id == 4000,
           "cursor query should return events after the exclusive cursor");
    expect(log.query_after("app", 4000, 10).empty(), "cursor at latest event should return no events");
    expect(log.query("", 2).size() == 2, "limit should cap the query result");
    expect(log.query("other", 100).empty(), "name filter should exclude other programs");

    for (const std::uint64_t after : {999, 1000}) {
        pm_tiny::frame_t request;
        pm_tiny::append_events_query_request(request, "app", 1, true, after);
        pm_tiny::iframe_stream input(request);
        const auto response = pm_tiny::make_events_query_response(log, input);
        pm_tiny::iframe_stream output(*response);
        std::int32_t status = -1, count = 0;
        std::string message;
        std::uint64_t dropped = 0, oldest = 0, latest = 0;
        output >> status >> message >> dropped >> oldest >> latest >> count;
        const auto returned = pm_tiny::read_lifecycle_event_v2(output);
        std::uint8_t expired = 0;
        output >> expired;
        expect(status == 0 && count == 1 && returned.event_id == oldest &&
               dropped == 2 && latest == 4000 && expired == (after == 999),
               "only events dropped after the requested cursor should expire it");
    }

    // JSONL serialization.
    pm_tiny::lifecycle_event event = make_event(1700000000123LL,
                                                pm_tiny::lifecycle_event_kind::memory_breach, "we\"ird\nname");
    event.generation = 4;
    event.value_kib = 2048;
    event.detail = "rss over threshold";
    const auto line = pm_tiny::lifecycle_event_to_jsonl(event);
    expect(line.find("\"event_id\":0") != std::string::npos, "jsonl should carry event id");
    expect(line.find("\"ts_ms\":1700000000123") != std::string::npos, "jsonl should carry timestamp");
    expect(line.find("\"event\":\"memory_breach\"") != std::string::npos, "jsonl should carry event kind");
    expect(line.find("\"name\":\"we\\\"ird\\nname\"") != std::string::npos, "jsonl should escape name");
    expect(line.find("\"value_kib\":2048") != std::string::npos, "jsonl should carry memory value");
    expect(line.find('\n') == std::string::npos, "jsonl must be a single line");

    pm_tiny::lifecycle_event_log initial_failure_log;
    initial_failure_log.mark_persistence_failure("cannot open events.jsonl");
    expect(initial_failure_log.persistence_degraded() &&
           initial_failure_log.persistence_error() == "cannot open events.jsonl" &&
           initial_failure_log.persistence_failure_count() == 1,
           "initial persistence failure should be observable");
    initial_failure_log.set_line_sink([](const std::string &, std::string &) { return true; });
    initial_failure_log.record(make_event(5, pm_tiny::lifecycle_event_kind::start, "app"));
    expect(!initial_failure_log.persistence_degraded() &&
           initial_failure_log.persistence_error().empty() &&
           initial_failure_log.persistence_failure_count() == 1,
           "successful persistence should recover degraded state");

    pm_tiny::lifecycle_event_log failing_log;
    failing_log.set_line_sink([](const std::string &, std::string &error) {
        error = "disk full";
        return false;
    });
    failing_log.record(make_event(6, pm_tiny::lifecycle_event_kind::exit, "app"));
    expect(failing_log.persistence_degraded() && failing_log.persistence_error() == "disk full" &&
           failing_log.persistence_failure_count() == 1,
           "sink failure should be observable without dropping the memory event");

    pm_tiny::lifecycle_event exit_event = make_event(5, pm_tiny::lifecycle_event_kind::exit, "app");
    exit_event.code = 11;
    exit_event.core_dumped = true;
    exit_event.uptime_ms = 42;
    exit_event.restart_count = 2;
    const auto exit_line = pm_tiny::lifecycle_event_to_jsonl(exit_event);
    expect(exit_line.find("\"code\":11") != std::string::npos, "exit jsonl should carry code");
    expect(exit_line.find("\"core_dumped\":true") != std::string::npos, "exit jsonl should carry core dump flag");
    expect(exit_line.find("\"uptime_ms\":42") != std::string::npos, "exit jsonl should carry uptime");
    expect(exit_line.find("\"restart_count\":2") != std::string::npos, "exit jsonl should carry restart count");

    std::cout << "lifecycle_event_test passed" << std::endl;
    return EXIT_SUCCESS;
}
