#ifndef PM_TINY_CORE_PROG_CFG_H
#define PM_TINY_CORE_PROG_CFG_H

#include "pm_tiny_enum.h"
#include "program_log.h"

#include <string>
#include <vector>

namespace pm_tiny {

constexpr int restart_duration_max_ms = 24 * 60 * 60 * 1000;
constexpr int restart_attempts_max = 100000;

struct prog_cfg_t {
    std::string name;
    std::string cwd;
    std::string executable;
    std::vector<std::string> args;
    int kill_timeout_s = 3;
    std::string run_as;
    std::vector<std::string> envs;
    std::vector<std::string> depends_on;
    int start_timeout = 0;
    failure_action_t failure_action = failure_action_t::SKIP;
    bool daemon = true;
    int heartbeat_timeout = -1;
    std::vector<std::string> env_vars;
    int oom_score_adj = 0;
    bool pty = false;
    log_mode_t log_mode = log_mode_t::split;
    std::string log_dir;
    std::string log_file_name;
    int log_max_size_kb = 4096;
    int log_archive_count = 3;
    int restart_delay_ms = 1000;
    int restart_max_delay_ms = 30000;
    int restart_window_ms = 60000;
    int restart_max_attempts = 10;
    int restart_reset_after_ms = 60000;
    int memory_limit_kb = 0;          // hard memory limit in KiB enforced via cgroup/Job Object; 0 disables
    int memory_threshold_kb = 0;      // soft RSS threshold in KiB monitored by the daemon; 0 disables
    int memory_threshold_samples = 3; // consecutive over-threshold samples required before acting
    int memory_check_interval_s = 10; // RSS sampling interval in seconds
};

} // namespace pm_tiny

#endif
