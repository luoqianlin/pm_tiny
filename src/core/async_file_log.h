#pragma once

#include "program_log.h"

#include <memory>

namespace pm_tiny {

struct file_log_status {
    log_sink_health health;
    std::uint64_t failures = 0;
    std::int64_t retry_remaining_ms = 0;
};

enum class file_log_kind { program, daemon, events };
void start_file_log_workers();

class async_file_log {
public:
    async_file_log(std::vector<std::string> paths, std::size_t max_size, int archive_count,
                   file_log_kind kind = file_log_kind::program);
    // Use the synchronous open for the daemon's startup diagnostics only.
    bool open_at_startup(std::string &error);
    void open();
    void append(std::size_t stream, std::string data);
    void finish();
    file_log_status status() const;

private:
    struct state;
    struct status_state;
    std::shared_ptr<status_state> status_;
    std::shared_ptr<state> state_;
};

} // namespace pm_tiny
