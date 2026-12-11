#include "cli_response.h"

#include "daemon_info.h"
#include "daemon_info_renderer.h"
#include "dependency_graph_renderer.h"
#include "inspect_renderer.h"
#include "lifecycle_event.h"
#include "process_list.h"
#include "process_list_renderer.h"
#include "protocol_v3.h"
#include "runtime_snapshot.h"
#include "pm_tiny.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace pm_tiny {
namespace cli {
namespace {

std::string trim_message(std::string message) {
    if (message.compare(0, 4, "ERR ") == 0) message.erase(0, 4);
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) message.pop_back();
    return message;
}

std::string error_text(std::int32_t status, const std::string &message) {
    const auto clean = trim_message(message);
    if (clean.compare(0, 10, "pm: error(") == 0) return clean + "\n";
    return "pm: error(" + std::to_string(status) + "): " + clean + "\n";
}

bool action_is_silent(command_kind kind) {
    return kind == command_kind::stop || kind == command_kind::restart ||
           kind == command_kind::remove || kind == command_kind::save ||
           kind == command_kind::reload || kind == command_kind::quit;
}

bool should_post_list(const parsed_command &command) {
    if (command.no_list || command.show_log) return false;
    return command.kind == command_kind::stop || command.kind == command_kind::restart ||
           command.kind == command_kind::remove || command.kind == command_kind::reload;
}

std::string format_event_timestamp(std::int64_t ts_ms) {
    const std::time_t seconds = static_cast<std::time_t>(ts_ms / 1000);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                  local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                  local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<int>(ts_ms % 1000));
    return buffer;
}

std::string render_events(const std::vector<lifecycle_event> &events,
                          std::uint64_t dropped,
                          std::uint64_t oldest,
                          std::uint64_t latest,
                          std::uint64_t after,
                          bool cursor_expired,
                          bool as_json) {
    if (as_json) {
        std::string out = "{\"dropped\":" + std::to_string(dropped) +
            ",\"oldest_event_id\":" + std::to_string(oldest) +
            ",\"latest_event_id\":" + std::to_string(latest) +
            ",\"cursor_expired\":" + (cursor_expired ? "true" : "false") +
            ",\"next_after\":" + std::to_string(events.empty() ? after : events.back().event_id) +
            ",\"events\":[";
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto &event = events[i];
            if (i != 0) out += ",";
            out += "{\"event_id\":" + std::to_string(event.event_id) +
                   ",\"ts_ms\":" + std::to_string(event.time_unix_ms) +
                   ",\"event\":\"" + lifecycle_event_kind_name(event.kind) +
                   "\",\"name\":\"" + lifecycle_event_json_escape(event.name) +
                   "\",\"generation\":" + std::to_string(event.generation);
            if (event.kind == lifecycle_event_kind::exit ||
                event.kind == lifecycle_event_kind::memory_limit_oom) {
                out += ",\"code\":" + std::to_string(event.code) +
                       ",\"core_dumped\":" + (event.core_dumped ? "true" : "false");
                if (event.uptime_ms >= 0) out += ",\"uptime_ms\":" + std::to_string(event.uptime_ms);
                if (event.restart_count >= 0)
                    out += ",\"restart_count\":" + std::to_string(event.restart_count);
            }
            if (event.value_kib >= 0) out += ",\"value_kib\":" + std::to_string(event.value_kib);
            if (!event.detail.empty())
                out += ",\"detail\":\"" + lifecycle_event_json_escape(event.detail) + "\"";
            out += "}";
        }
        out += "]}\n";
        return out;
    }
    std::string out;
    if (dropped > 0) {
        out += "note: " + std::to_string(dropped) + " older events were dropped from the ring\n";
    }
    if (events.empty()) {
        out += "no lifecycle events recorded\n";
        return out;
    }
    for (const auto &event : events) {
        out += format_event_timestamp(event.time_unix_ms);
        out += "  id=" + std::to_string(event.event_id);
        out += "  ";
        out += lifecycle_event_kind_name(event.kind);
        if (!event.name.empty()) out += "  " + event.name;
        if (event.generation != 0) out += "  gen=" + std::to_string(event.generation);
        if (event.kind == lifecycle_event_kind::exit ||
            event.kind == lifecycle_event_kind::memory_limit_oom) {
            out += "  code=" + std::to_string(event.code);
            if (event.core_dumped) out += "  core_dumped";
        }
        if (event.value_kib >= 0) out += "  value_kib=" + std::to_string(event.value_kib);
        if (!event.detail.empty()) out += "  " + event.detail;
        out += "\n";
    }
    return out;
}

} // namespace

wait_progress evaluate_wait_progress(const parsed_command &command,
                                     const std::vector<process_list_entry> &entries) {
    wait_progress progress;
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const process_list_entry &entry) {
        return entry.name == command.name;
    });
    if (found == entries.end()) return progress;
    progress.found = true;
    progress.state = pm_state_to_str(found->state);
    progress.pid = found->pid;
    progress.generation = found->generation;
    progress.matched = progress.state == command.wait_state &&
        (!command.wait_generation_set || progress.generation == command.wait_generation);
    return progress;
}

wait_execution_result execute_wait(const parsed_command &command,
                                   const wait_snapshot_fetcher &fetch_snapshot,
                                   const wait_sleeper &sleep_for,
                                   const wait_interrupt_check &is_interrupted) {
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + std::chrono::milliseconds(command.wait_timeout_ms);
    auto elapsed_ms = [&]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
    };

    wait_execution_result result;
    while (true) {
        if (is_interrupted()) {
            result.state = wait_execution_state::interrupted;
            result.elapsed_ms = elapsed_ms();
            return result;
        }

        std::vector<process_list_entry> entries;
        const bool fetched = std::chrono::steady_clock::now() < deadline &&
            fetch_snapshot(deadline, entries, result.error);
        result.elapsed_ms = elapsed_ms();
        if (is_interrupted()) {
            result.state = wait_execution_state::interrupted;
            return result;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            result.state = wait_execution_state::timed_out;
            return result;
        }
        if (!fetched) {
            result.state = wait_execution_state::request_failed;
            return result;
        }
        result.progress = evaluate_wait_progress(command, entries);
        if (result.progress.matched) {
            result.state = wait_execution_state::reached;
            return result;
        }

        const auto remaining = command.wait_timeout_ms - result.elapsed_ms;
        sleep_for(static_cast<std::int32_t>(std::min<std::int64_t>(
            command.wait_interval_ms, remaining)));
    }
}

std::string render_wait_result(const parsed_command &command,
                               const wait_progress &progress,
                               std::int64_t elapsed_ms,
                               bool success) {
    if (command.wait_json) {
        std::string out = "{\"ok\":" + std::string(success ? "true" : "false") +
            ",\"name\":\"" + lifecycle_event_json_escape(command.name) + "\"";
        if (progress.found) {
            out += ",\"state\":\"" + progress.state + "\",\"pid\":" +
                   std::to_string(progress.pid) + ",\"generation\":" +
                   std::to_string(progress.generation);
        } else {
            out += ",\"state\":null,\"pid\":null,\"generation\":null";
        }
        out += ",\"elapsed_ms\":" + std::to_string(elapsed_ms);
        if (!success) out += ",\"error\":{\"code\":\"TIMEOUT\",\"retryable\":true}";
        out += "}\n";
        return out;
    }
    if (success) {
        return "`" + command.name + "` reached state " + progress.state +
               " at generation " + std::to_string(progress.generation) +
               " after " + std::to_string(elapsed_ms) + " ms\n";
    }
    return "pm: wait timed out for `" + command.name + "` at state `" +
        command.wait_state + "` after " + std::to_string(elapsed_ms) + " ms\n";
}

cli_response_result interpret_control_response(
    const parsed_command &command,
    const frame_t &payload,
    const std::string &client_version,
    const list_render_options *list_options,
    const dependency_graph_render_options *graph_options) {
    iframe_stream stream(payload);
    std::int32_t status = -1;
    std::string message;
    stream >> status >> message;

    cli_response_result result;
    if (status != 0) {
        result.stderr_text = error_text(status, message);
        return result;
    }
    result.success = true;
    result.post_list = should_post_list(command);

    if (command.kind == command_kind::list || command.kind == command_kind::graph) {
        const auto entries = read_process_list(stream);
        if (command.kind == command_kind::graph) {
            if (graph_options == nullptr) throw protocol_error("missing graph render options");
            result.stdout_text = render_dependency_graph(entries, *graph_options);
        } else {
            if (list_options == nullptr) throw protocol_error("missing list render options");
            result.stdout_text = render_process_list(entries, *list_options);
        }
    } else if (command.kind == command_kind::wait) {
        result.process_entries = read_process_list(stream);
    } else if (command.kind == command_kind::inspect) {
        result.stdout_text = render_inspect_snapshot(read_inspect_snapshot(stream));
    } else if (command.kind == command_kind::events) {
        std::uint64_t dropped = 0;
        std::uint64_t oldest = 0;
        std::uint64_t latest = 0;
        std::int32_t count = 0;
        if (command.events_cursor) stream >> dropped >> oldest >> latest >> count;
        else stream >> dropped >> count;
        if (count < 0 || count > 100000) throw protocol_error("invalid events count");
        std::vector<lifecycle_event> events;
        events.reserve(static_cast<std::size_t>(count));
        for (std::int32_t index = 0; index < count; ++index) {
            events.push_back(command.events_cursor ? read_lifecycle_event_v2(stream)
                                                   : read_lifecycle_event(stream));
        }
        std::uint8_t cursor_expired = 0;
        if (command.events_cursor && stream.remaining_size() != 0) stream >> cursor_expired;
        if (cursor_expired > 1 || stream.remaining_size() != 0)
            throw protocol_error("invalid events response");
        result.stdout_text = render_events(events, dropped, oldest, latest, command.events_after,
                                            cursor_expired != 0, command.events_json);
    } else if (command.kind == command_kind::capabilities) {
        result.stdout_text = render_daemon_capabilities(read_daemon_info(stream));
    } else if (command.kind == command_kind::info) {
        result.stdout_text = render_daemon_info(read_daemon_info(stream), command.info_json);
    } else if (command.kind == command_kind::version) {
        std::string daemon_version;
        stream >> daemon_version;
        result.stdout_text = "pm: " + client_version + "\npm_tiny: " + daemon_version + "\n";
    } else if (command.kind == command_kind::quit) {
        std::int32_t pid = -1;
        stream >> pid;
        result.daemon_pid = pid;
    } else if (command.kind == command_kind::start) {
        const auto start = read_start_response(stream.remaining_frame());
        if (start.result == start_result::blocked) {
            result.success = false;
            std::string blocked;
            for (std::size_t i = 0; i < start.blocked_by.size(); ++i) {
                if (i != 0) blocked += ",";
                blocked += start.blocked_by[i];
            }
            result.stderr_text = "pm: error(-7): blocked `" + command.start.name + "` by: " + blocked + "\n";
        } else if (command.start.show_log) {
            result.stream_expected = true;
        } else if (start.result == start_result::started) {
            result.stdout_text = "started `" + command.start.name + "` pid=" + std::to_string(start.pid);
            if (command.start.create) result.stdout_text += "; run `pm save` to persist";
            result.stdout_text += "\n";
        } else {
            result.stdout_text = "waiting `" + command.start.name + "`";
            if (!start.blocked_by.empty()) {
                result.stdout_text += " for: ";
                for (std::size_t i = 0; i < start.blocked_by.size(); ++i) {
                    if (i != 0) result.stdout_text += ",";
                    result.stdout_text += start.blocked_by[i];
                }
            }
            result.stdout_text += "\n";
        }
    } else if (command.kind == command_kind::log ||
               (command.kind == command_kind::restart && command.show_log)) {
        result.log_response = read_program_log_response(stream);
        const auto expected_mode = command.log_history ? log_request_mode::history : log_request_mode::live;
        if (result.log_response.mode != expected_mode)
            throw protocol_error("program-log response mode mismatch");
        if (command.kind == command_kind::log && command.log_history)
            result.stdout_text = format_program_log_history_header(command.name, result.log_response);
        result.stream_expected = true;
    } else if (!action_is_silent(command.kind)) {
        result.stdout_text = trim_message(message);
        if (!result.stdout_text.empty()) result.stdout_text += "\n";
    }
    return result;
}

} // namespace cli
} // namespace pm_tiny
