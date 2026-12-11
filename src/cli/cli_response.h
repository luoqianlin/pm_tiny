#pragma once

#include "cli_command.h"
#include "frame_stream.hpp"
#include "process_list.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pm_tiny {
namespace cli {

struct cli_response_result {
    bool success = false;
    bool stream_expected = false;
    bool post_list = false;
    std::int64_t daemon_pid = -1;
    program_log_response log_response;
    std::string stdout_text;
    std::string stderr_text;
    std::vector<process_list_entry> process_entries;
};

struct wait_progress {
    bool found = false;
    bool matched = false;
    std::string state;
    std::int64_t pid = -1;
    std::uint64_t generation = 0;
};

enum class wait_execution_state { reached, timed_out, interrupted, request_failed };

struct wait_execution_result {
    wait_execution_state state = wait_execution_state::request_failed;
    wait_progress progress;
    std::int64_t elapsed_ms = 0;
    std::string error;
};

using wait_deadline = std::chrono::steady_clock::time_point;
using wait_snapshot_fetcher = std::function<bool(wait_deadline, std::vector<process_list_entry> &, std::string &)>;
using wait_sleeper = std::function<void(std::int32_t)>;
using wait_interrupt_check = std::function<bool()>;

wait_progress evaluate_wait_progress(const parsed_command &command,
                                     const std::vector<process_list_entry> &entries);
wait_execution_result execute_wait(const parsed_command &command,
                                   const wait_snapshot_fetcher &fetch_snapshot,
                                   const wait_sleeper &sleep_for,
                                   const wait_interrupt_check &is_interrupted);
std::string render_wait_result(const parsed_command &command,
                               const wait_progress &progress,
                               std::int64_t elapsed_ms,
                               bool success);

cli_response_result interpret_control_response(
    const parsed_command &command,
    const frame_t &payload,
    const std::string &client_version,
    const list_render_options *list_options = nullptr,
    const dependency_graph_render_options *graph_options = nullptr);

} // namespace cli
} // namespace pm_tiny
