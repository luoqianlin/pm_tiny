#include "cli_command.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {
void expect(bool condition, const char *message) {
    if (!condition) { std::cerr << message << std::endl; std::abort(); }
}
pm_tiny::cli::command_parse_result parse(std::initializer_list<const char *> args) {
    std::vector<std::string> values;
    for (const auto *arg : args) values.emplace_back(arg);
    return pm_tiny::cli::parse_command_line(values);
}
}

int main() {
    using pm_tiny::cli::command_kind;
    auto list = parse({"pm", "status", "--json", "--no-color"});
    expect(list.success && list.command.kind == command_kind::list, "status alias should parse as list");
    expect(list.command.list_options.json && list.command.list_options.no_color, "list options should parse");
    expect(!parse({"pm", "list", "--wide", "--json"}).success, "wide and json should conflict");
    auto info = parse({"pm", "info", "--json"});
    expect(info.success && info.command.kind == command_kind::info && info.command.info_json,
           "info --json should parse");
    expect(!parse({"pm", "info", "extra"}).success, "info extra argument should fail");
    auto capabilities = parse({"pm", "capabilities", "--json"});
    expect(capabilities.success && capabilities.command.kind == command_kind::capabilities,
           "capabilities --json should parse");
    expect(!parse({"pm", "capabilities"}).success, "capabilities should require --json");

    auto wait = parse({"pm", "wait", "api", "--state", "starting", "--generation", "7",
                       "--timeout-ms", "5000", "--interval-ms", "25", "--json"});
    expect(wait.success && wait.command.kind == command_kind::wait && wait.command.name == "api" &&
           wait.command.wait_state == "starting" && wait.command.wait_generation_set &&
           wait.command.wait_generation == 7 && wait.command.wait_timeout_ms == 5000 &&
           wait.command.wait_interval_ms == 25 && wait.command.wait_json,
           "wait options should parse");
    expect(!parse({"pm", "wait", "api", "--state", "unknown"}).success,
           "wait should reject unknown states");
    expect(!parse({"pm", "wait", "api", "--interval-ms", "0"}).success,
           "wait interval must be positive");

    auto graph = parse({"pm", "graph", "--no-color", "api", "--json"});
    expect(graph.success && graph.command.kind == command_kind::graph, "graph command should parse");
    expect(graph.command.graph_options.focus == "api" && graph.command.graph_options.json &&
           graph.command.graph_options.no_color, "graph options should parse in any order");
    expect(parse({"pm", "dag", "worker", "--dot"}).command.kind == command_kind::graph,
           "dag alias should parse");
    expect(!parse({"pm", "graph", "--json", "--dot"}).success, "graph formats should conflict");

    auto restart = parse({"pm", "restart", "app", "--log"});
    expect(restart.success && restart.command.name == "app" && restart.command.show_log,
           "restart --log should parse");
    auto restart_no_list = parse({"pm", "restart", "app", "--log", "--no-list"});
    expect(restart_no_list.success && restart_no_list.command.show_log && restart_no_list.command.no_list,
           "restart --log --no-list should parse");
    auto stop_no_list = parse({"pm", "stop", "app", "--no-list"});
    auto delete_no_list = parse({"pm", "delete", "app", "--no-list"});
    auto reload_no_list = parse({"pm", "reload", "--no-list"});
    expect(stop_no_list.success && stop_no_list.command.no_list,
           "stop --no-list should parse");
    expect(delete_no_list.success && delete_no_list.command.no_list,
           "delete --no-list should parse");
    expect(reload_no_list.success && reload_no_list.command.no_list,
           "reload --no-list should parse");
    expect(!parse({"pm", "save", "--no-list"}).success, "save should reject --no-list");
    expect(!parse({"pm", "quit", "--no-list"}).success, "quit should reject --no-list");
    expect(!parse({"pm", "stop"}).success, "named command should require a name");
    auto history = parse({"pm", "log", "app", "--history"});
    expect(history.success && history.command.kind == command_kind::log && history.command.log_history,
           "log --history should parse");
    expect(!parse({"pm", "log", "app", "--follow"}).success,
           "unknown log option should fail");
    expect(!parse({"pm", "restart", "app", "--history"}).success,
           "restart should reject --history");

    auto start = parse({"pm", "start", "api", "--kill-timeout", "5",
                        "--depends-on", "db", "--depends-on", "cache", "--failure-action", "restart",
                        "--heartbeat-timeout", "9", "--env", "A=B", "--no-pty", "--log",
                        "--log-mode", "combined", "--log-dir", "var/log", "--log-file-name", "api.log",
                        "--log-max-size-kb", "8192", "--log-archive-count", "5", "--",
                        "./server", "--flag", "value with space", "", "-x"});
    expect(start.success && start.command.kind == command_kind::start, "start should parse");
    expect(start.command.start.name == "api" && start.command.start.kill_timeout_sec == 5,
           "start scalar options should parse");
    expect(start.command.start.depends_on == std::vector<std::string>({"db", "cache"}),
           "repeated dependencies should parse");
    expect(start.command.start.failure_action == pm_tiny::failure_action_t::RESTART,
           "failure action should parse");
    expect(!start.command.start.pty && start.command.start.show_log, "start flags should parse");
    expect(start.command.start.log_mode == pm_tiny::log_mode_t::combined &&
           start.command.start.log_dir == "var/log" && start.command.start.log_file_name == "api.log" &&
           start.command.start.log_max_size_kb == 8192 && start.command.start.log_archive_count == 5,
           "log definition options should parse");
    expect(start.command.start.executable == "./server" &&
           start.command.start.args == std::vector<std::string>({"--flag", "value with space", "", "-x"}),
           "argv after -- should be preserved exactly");
    expect(parse({"pm", "start", "configured", "--log"}).success,
           "configured start with log should parse");
    expect(!parse({"pm", "start", "app", "--kill-timeout", "invalid", "--", "/bin/true"}).success,
           "invalid integer should fail");
    expect(!parse({"pm", "start", "app", "--unknown"}).success, "unknown start option should fail");
    expect(!parse({"pm", "start", "app", "--name", "old", "--", "/bin/true"}).success,
           "removed --name should fail");
    expect(!parse({"pm", "start", "app", "--no_daemon", "--", "/bin/true"}).success,
           "underscore options should fail");
    expect(!parse({"pm", "start", "app", "--env", "PM_TINY_HOME=x", "--", "/bin/true"}).success,
           "reserved environment overrides should fail");
    expect(!parse({"pm", "start"}).success, "start should require a name");
    expect(!parse({"pm", "start", "configured", "--log-mode", "split"}).success,
           "log definition option without executable should fail");
    expect(!parse({"pm", "start", "app", "--log-mode", "bad", "--", "/bin/true"}).success,
           "invalid log mode should fail");
    expect(!parse({"pm", "start", "app", "--log-archive-count", "101", "--", "/bin/true"}).success,
           "invalid log archive count should fail");

    expect(pm_tiny::cli::command_protocol_type(command_kind::restart) == 0x28,
           "restart protocol mapping should be shared");
    expect(pm_tiny::cli::command_protocol_type(command_kind::info) == 0x36,
           "info protocol mapping should be shared");
    expect(pm_tiny::cli::command_usage("pm", true).find("info [--json]") != std::string::npos,
           "info help text missing");
    expect(pm_tiny::cli::command_usage("pm", true).find("log <name> [--history]") != std::string::npos,
           "log history help text missing");
    expect(parse({"pm", "shutdown"}).command.kind == command_kind::quit, "shutdown alias should parse");

    const auto events_all = parse({"pm", "events"});
    expect(events_all.success && events_all.command.kind == command_kind::events &&
           events_all.command.events_name.empty() && events_all.command.events_limit == 100 &&
           !events_all.command.events_json,
           "events defaults should parse");
    const auto events_named = parse({"pm", "events", "api", "--limit", "5", "--json"});
    expect(events_named.success && events_named.command.events_name == "api" &&
           events_named.command.events_limit == 5 && events_named.command.events_json,
           "events options should parse");
    expect(!parse({"pm", "events", "--limit"}).success, "events --limit requires a value");
    expect(!parse({"pm", "events", "--limit", "-1"}).success, "events --limit must be >= 0");
    expect(!parse({"pm", "events", "a", "b"}).success, "events accepts one name");
    expect(!parse({"pm", "events", "--bogus"}).success, "events rejects unknown options");
    expect(pm_tiny::cli::command_protocol_type(command_kind::events) == 0x38,
           "events protocol mapping should be shared");
    expect(pm_tiny::cli::command_usage("pm", true).find("events [name] [--limit N] [--after EVENT_ID] [--json]") !=
           std::string::npos, "events help text missing");
    const auto events_cursor = parse({"pm", "events", "api", "--after", "18446744073709551615", "--json"});
    expect(events_cursor.success && events_cursor.command.events_after_set &&
           events_cursor.command.events_after == UINT64_MAX,
           "events cursor should support the full unsigned range");
    expect(!parse({"pm", "events", "--after", "-1"}).success,
           "events cursor should reject negative values");

    const auto memory_start = parse({"pm", "start", "app", "--memory-limit-kb", "262144",
                                     "--memory-threshold-kb", "200000", "--memory-threshold-samples", "5",
                                     "--memory-check-interval-s", "15", "--", "/bin/true"});
    expect(memory_start.success && memory_start.command.start.memory_limit_kb == 262144 &&
           memory_start.command.start.memory_threshold_kb == 200000 &&
           memory_start.command.start.memory_threshold_samples == 5 &&
           memory_start.command.start.memory_check_interval_s == 15,
           "memory start options should parse");
    expect(!parse({"pm", "start", "app", "--memory-threshold-kb", "10"}).success,
           "memory options require an executable definition");
    return 0;
}
