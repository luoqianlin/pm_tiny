//
// Created by qianlinluo@foxmail.com on 2022/6/27.
//
#include "pm_tiny_server.h"
#include "time_util.h"
#include "daemon_log.h"
#include "signal_util.h"
#include "globals.h"
#include "prog_cfg.h"
#include "launch_environment.h"
#include <termios.h>
#include <unistd.h>
#include <algorithm>
#include <cstring>
#include <sys/prctl.h>
#include <grp.h>
#include <poll.h>
#include "android_lmkd.h"
#include "child_launch_context.h"
#include "pm_tiny_funcs.h"
#include "platform/linux/cgroup_fs.h"

namespace pm_tiny {

namespace {
class signal_mask_guard {
public:
    bool block_all() {
        if (mgr::utils::signal::sigprocmask_allsigs(SIG_BLOCK, &old_mask_) == -1) return false;
        active_ = true;
        return true;
    }

    void restore() {
        if (!active_) return;
        sigprocmask(SIG_SETMASK, &old_mask_, nullptr);
        active_ = false;
    }

    ~signal_mask_guard() { restore(); }

private:
    sigset_t old_mask_{};
    bool active_ = false;
};

std::string env_key(const std::string &entry) {
    const auto separator = entry.find('=');
    return separator == std::string::npos ? std::string() : entry.substr(0, separator);
}

std::string find_env_value(const std::vector<std::string> &environment, const std::string &key) {
    for (const auto &entry : environment) {
        if (env_key(entry) == key) return entry.substr(key.size() + 1);
    }
    return {};
}

bool resolve_executable_candidate(const std::string &candidate, std::string &resolved) {
    char path[PATH_MAX];
    if (realpath(candidate.c_str(), path) == nullptr) return false;
    struct stat info{};
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode) || access(path, X_OK) != 0) return false;
    resolved = path;
    return true;
}

bool resolve_working_directory(const std::string &configured,
                               std::string &resolved,
                               std::string &error_message) {
    char path[PATH_MAX];
    if (realpath(configured.c_str(), path) == nullptr) {
        const int error = errno;
        error_message = "working directory " +
                        std::string(error == ENOTDIR ? "is not a directory: " :
                                    error == ENOENT ? "does not exist: " : "cannot be accessed: ") +
                        configured;
        if (error != ENOENT && error != ENOTDIR)
            error_message += ": " + std::string(std::strerror(error));
        errno = error;
        return false;
    }
    struct stat info{};
    if (stat(path, &info) != 0) {
        const int error = errno;
        error_message = "working directory cannot be accessed: " + configured + ": " +
                        std::strerror(error);
        errno = error;
        return false;
    }
    if (!S_ISDIR(info.st_mode)) {
        errno = ENOTDIR;
        error_message = "working directory is not a directory: " + configured;
        return false;
    }
    resolved = path;
    error_message.clear();
    return true;
}

std::string resolve_executable(const prog_info_t &prog,
                               const std::vector<std::string> &environment,
                               const std::string &cwd) {
    std::string resolved;
    if (prog.executable.find('/') != std::string::npos) {
        const auto candidate = !prog.executable.empty() && prog.executable[0] == '/'
            ? prog.executable : cwd + "/" + prog.executable;
        return resolve_executable_candidate(candidate, resolved) ? resolved : std::string();
    }
    if (resolve_executable_candidate(cwd + "/" + prog.executable, resolved)) return resolved;
    const auto path = find_env_value(environment, "PATH");
    std::size_t begin = 0;
    while (begin <= path.size()) {
        const auto end = path.find(':', begin);
        const auto directory = path.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        const auto search_directory = directory.empty() ? std::string(".") : directory;
        const auto base = !search_directory.empty() && search_directory[0] == '/'
            ? search_directory : cwd + "/" + search_directory;
        const auto candidate = base + "/" + prog.executable;
        if (resolve_executable_candidate(candidate, resolved)) return resolved;
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return {};
}

enum class child_launch_stage : int {
    process_setup = 1,
    standard_streams = 2,
    identity = 3,
    working_directory = 4,
    executable = 5
};

struct child_launch_failure {
    int stage = 0;
    int error = 0;
};

ssize_t read_child_launch_failure(int fd, child_launch_failure &failure) {
    auto *data = reinterpret_cast<unsigned char *>(&failure);
    std::size_t offset = 0;
    while (offset < sizeof(failure)) {
        const ssize_t count = pm_tiny::safe_read(fd, data + offset, sizeof(failure) - offset);
        if (count < 0) return -1;
        if (count == 0) {
            if (offset == 0) return 0;
            errno = EPROTO;
            return -1;
        }
        offset += static_cast<std::size_t>(count);
    }
    return static_cast<ssize_t>(offset);
}

std::string child_launch_error_message(const prog_info_t &prog,
                                       const child_launch_failure &failure) {
    const auto reason = std::string(std::strerror(failure.error));
    switch (static_cast<child_launch_stage>(failure.stage)) {
        case child_launch_stage::standard_streams:
            return "cannot configure standard streams: " + reason;
        case child_launch_stage::identity:
            return "cannot switch process identity: " + reason;
        case child_launch_stage::working_directory:
            return "cannot enter working directory `" + prog.work_dir + "`: " + reason;
        case child_launch_stage::executable:
            return "cannot execute `" + prog.executable + "`: " + reason;
        default:
            return "cannot configure child process: " + reason;
    }
}
}

bool pm_tiny_server_t::init_process_tree(const std::string &mode, const std::string &root) {
    if (!process_tree) process_tree = std::make_shared<process_tree_controller>();
    process_tree_mode requested;
    std::string reason;
    if (!parse_process_tree_mode(mode, requested)) {
        PM_TINY_DLOG_ERROR("invalid pm_tiny_process_tree_mode: %s", mode.c_str());
        return false;
    }
    std::string instance = pm_tiny_lock_file.empty() ? pm_tiny_home_dir : pm_tiny_lock_file;
    subreaper_enabled = process_tree_controller::enable_subreaper(reason);
    subreaper_error = subreaper_enabled ? std::string() : reason;
    if (!subreaper_enabled) {
        PM_TINY_DLOG_ERROR("child-subreaper unavailable, process tree cleanup is degraded: %s", reason.c_str());
    }
    if (!process_tree->initialize(requested, root, instance, reason)) {
        PM_TINY_DLOG_ERROR("process tree controller initialization failed: %s", reason.c_str());
        return false;
    }
    if (requested == process_tree_mode::auto_detect &&
        process_tree->effective_mode() == process_tree_mode::process_group) {
        PM_TINY_DLOG_ERROR("process tree degraded to process_group: %s", reason.c_str());
    }
    PM_TINY_DLOG_INFO("process tree mode requested=%s effective=%s root=%s",
                  process_tree_mode_name(requested),
                  process_tree_mode_name(process_tree->effective_mode()),
                  process_tree->root().empty() ? "<process-group>" : process_tree->root().c_str());
    return true;
}

    static void reset_sighandlers_and_unblock_sigs() {
        mgr::utils::signal::bb_signals(0
                                       + (1 << SIGCHLD)
                                       + (1 << SIGALRM)
                                       + (1 << SIGTERM)
                                       + (1 << SIGQUIT)
                                       + (1 << SIGINT)
                                       + (1 << SIGHUP)
                                       + (1 << SIGTSTP)
                                       + (1 << SIGSTOP)
                                       + (1 << SIGPIPE), SIG_DFL);
//        /* Setup default signals for the new process */
//        for (int i = 1; i <= NSIG; i++)
//            signal(i, SIG_DFL);
        mgr::utils::signal::sigprocmask_allsigs(SIG_UNBLOCK, nullptr);
    }


    int pm_tiny_server_t::parse_cfg() {
        if (parse_cfg(this->pm_tiny_progs) != 0) return -1;
        std::string error_message;
        if (!rebuild_dependency_graph(pm_tiny_progs, error_message)) {
            PM_TINY_DLOG_ERROR("%s", error_message.c_str());
            return -1;
        }
        return 0;
    }

    std::unique_ptr<reload_config_t>
    pm_tiny_server_t::parse_cfg2() {
        proglist_t pl;
        if (parse_cfg(pl) != 0) {
            return std::make_unique<reload_config_t>(std::move(pl), dependency_graph{}, false,
                                                     "cannot load program configuration");
        }
        dependency_graph graph;
        std::string error_message;
        const auto progs = std::vector<prog_ptr_t>(pl.begin(), pl.end());
        const bool valid = build_prog_dependency_graph(progs, graph, error_message);
        auto rconfig=std::make_unique<reload_config_t>(std::move(pl), std::move(graph), valid,
                                                       std::move(error_message));
        return rconfig;
    }

    bool pm_tiny_server_t::is_prog_depends_valid(prog_ptr_t prog) {
        const auto progs = std::vector<prog_ptr_t>(this->pm_tiny_progs.begin(), this->pm_tiny_progs.end());
        std::vector<prog_ptr_t> candidate = progs;
        candidate.push_back(prog);
        dependency_graph graph;
        std::string error_message;
        const bool valid = build_prog_dependency_graph(candidate, graph, error_message);
        if (!valid) PM_TINY_DLOG_ERROR("%s", error_message.c_str());
        return valid;
    }

    void pm_tiny_server_t::parse_app_environ(const std::string &name,
                                             std::vector<std::string> &envs) const {
        auto app_envs = load_app_environ(name, this->pm_tiny_app_environ_dir);
        for (auto &env: app_envs) {
            envs.push_back(env);
        }
    }

    int pm_tiny_server_t::parse_cfg(proglist_t &progs) const {
        const std::string &cfg_path = this->pm_tiny_prog_cfg_file;
        auto load_result = load_prog_cfg(cfg_path, this->pm_tiny_app_environ_dir);
        if (!load_result.success) {
            PM_TINY_DLOG_ERROR("%s", load_result.error.c_str());
            return -1;
        }

        for (const auto &prog_cfg: load_result.programs) {
            auto &app_name = prog_cfg.name;
            const auto iter = std::find_if(progs.begin(), progs.end(),
                                           [&app_name](const prog_ptr_t &prog) {
                                               return prog->name == app_name;
                                           });
            if (iter != progs.end()) {
                PM_TINY_DLOG_INFO("name %s already exists ignore", app_name.c_str());
                continue;
            }
            std::vector<std::string> envs = prog_cfg.envs;
            auto prog_info = create_prog(prog_cfg, envs);
            if (prog_info) {
                prog_info->config_source = "file";
                prog_info->depends_on = prog_cfg.depends_on;
                prog_info->start_timeout = prog_cfg.start_timeout;
                prog_info->failure_action = prog_cfg.failure_action;
                prog_info->daemon = prog_cfg.daemon;
                prog_info->oom_score_adj = prog_cfg.oom_score_adj;
                prog_info->heartbeat_timeout = prog_cfg.heartbeat_timeout;
                prog_info->env_vars = prog_cfg.env_vars;
                prog_info->restart_config.delay_ms = prog_cfg.restart_delay_ms;
                prog_info->restart_config.max_delay_ms = prog_cfg.restart_max_delay_ms;
                prog_info->restart_config.window_ms = prog_cfg.restart_window_ms;
                prog_info->restart_config.max_attempts = prog_cfg.restart_max_attempts;
                prog_info->restart_config.reset_after_ms = prog_cfg.restart_reset_after_ms;
                progs.push_back(prog_info.release());
            }
        }
        return 0;
    }

    std::unique_ptr<prog_info_t> pm_tiny_server_t::create_prog(const prog_cfg_t &config,
                                                               const std::vector<std::string> &envs) const {
        const std::string &app_name = config.name;
        const std::string app_log_dir = config.log_dir.empty() ? this->pm_tiny_app_log_dir : config.log_dir;
        auto prog_info = std::make_unique<pm_tiny::prog_info_t>();
        prog_info->tree_controller = this->process_tree;
        prog_info->rpipefd[0] = prog_info->rpipefd[1] = -1;
        prog_info->use_pty = config.pty;
        prog_info->log_mode = config.log_mode;
        prog_info->log_dir = config.log_dir;
        prog_info->log_file_name = config.log_file_name;
        prog_info->log_max_size_kb = config.log_max_size_kb;
        prog_info->log_archive_count = config.log_archive_count;
        const auto names = derive_log_paths(app_log_dir, app_name, config.log_mode, config.log_file_name);
        for (std::size_t i = 0; i < names.size(); ++i) {
            prog_info->logfile[i] = names[i];
        }
        prog_info->name = app_name;
        prog_info->work_dir = config.cwd;
        prog_info->executable = config.executable;
        prog_info->args = config.args;
        prog_info->dead_count = 0;
        prog_info->last_dead_time_ms = 0;
        prog_info->instance.pid = -1;
        prog_info->envs = envs;
        if (prog_info->work_dir.empty()) {
            PM_TINY_DLOG_INFO("%s work dir is empty ignore", app_name.c_str());
            return nullptr;
        }
        if (prog_info->executable.empty()) {
            PM_TINY_DLOG_INFO("%s executable is empty ignore", app_name.c_str());
            return nullptr;
        }
        prog_info->kill_timeout_sec = config.kill_timeout_s;
        prog_info->run_as = config.run_as;
        prog_info->memory_limit_kb = config.memory_limit_kb;
        prog_info->memory_threshold_kb = config.memory_threshold_kb;
        prog_info->memory_threshold_samples = config.memory_threshold_samples;
        prog_info->memory_check_interval_s = config.memory_check_interval_s;
        return prog_info;
    }

    int pm_tiny_server_t::start_and_add_prog(const prog_ptr_t &prog) {
        const auto runtime_snapshot = dependency_runtime_.snapshot();
        proglist_t candidate = pm_tiny_progs;
        candidate.push_back(prog);
        dependency_graph graph;
        std::string error_message;
        const auto progs = std::vector<prog_ptr_t>(candidate.begin(), candidate.end());
        if (!build_prog_dependency_graph(progs, graph, error_message)) {
            PM_TINY_DLOG_ERROR("%s", error_message.c_str());
            return -1;
        }
        pm_tiny_progs.push_back(prog);
        dependency_graph_ = std::move(graph);
        dependency_runtime_.migrate(dependency_graph_, runtime_snapshot);
        const auto names = dependency_runtime_.request_closure(prog->name);
        for (auto candidate_prog : pm_tiny_progs) {
            if (dependency_runtime_.state(candidate_prog->name) == dependency_runtime_state::pending)
                candidate_prog->state = PM_TINY_PROG_STATE_WAITING_START;
        }
        auto start_progs = progs_from_names(names);
        const auto failures = spawn0(start_progs);
        if (!failures.empty()) {
            const int spawn_errno = errno == 0 ? EIO : errno;
            pm_tiny_progs.remove(prog);
            const auto remaining = std::vector<prog_ptr_t>(pm_tiny_progs.begin(), pm_tiny_progs.end());
            std::string rebuild_error;
            dependency_graph rebuilt;
            if (build_prog_dependency_graph(remaining, rebuilt, rebuild_error)) {
                dependency_graph_ = std::move(rebuilt);
                dependency_runtime_.migrate(dependency_graph_, runtime_snapshot);
            }
            errno = spawn_errno;
            return -1;
        }
        return 0;
    }

    int pm_tiny_server_t::start_prog(const prog_ptr_t &prog) {
        if (prog->instance.pid == -1) {
            int ret = spawn_prog(*prog);
            if (ret != -1) {
                prog->init_prog_log();
                prog->activate_pending_log_sessions();
                record_lifecycle_event(*this, make_prog_event(*prog, pm_tiny::lifecycle_event_kind::start));
            }
            return ret;
        }
        return 1;
    }

    int pm_tiny_server_t::request_start(const prog_ptr_t &prog) {
        for (const auto existing : pm_tiny_progs) {
            if (existing->state == PM_TINY_PROG_STATE_RUNING)
                dependency_runtime_.mark_ready(existing->name);
        }
        const auto names = dependency_runtime_.request_closure(prog->name);
        for (auto candidate_prog : pm_tiny_progs) {
            if (dependency_runtime_.state(candidate_prog->name) == dependency_runtime_state::pending)
                candidate_prog->state = PM_TINY_PROG_STATE_WAITING_START;
        }
        auto start_progs = progs_from_names(names);
        auto failures = spawn0(start_progs);
        return failures.empty() ? 0 : -1;
    }

    void pm_tiny_server_t::mark_dependency_stopped(const prog_ptr_t &prog) {
        dependency_runtime_.mark_idle(prog->name);
    }

/* Set terminal settings to reasonable defaults.
 * NB: careful, we can be called after vfork! */
    static void set_sane_term(void) {
        struct termios tty;

        tcgetattr(STDIN_FILENO, &tty);

        /* set control chars */
        tty.c_cc[VINTR] = 3;    /* C-c */
        tty.c_cc[VQUIT] = 28;    /* C-\ */
        tty.c_cc[VERASE] = 127;    /* C-? */
        tty.c_cc[VKILL] = 21;    /* C-u */
        tty.c_cc[VEOF] = 4;    /* C-d */
        tty.c_cc[VSTART] = 17;    /* C-q */
        tty.c_cc[VSTOP] = 19;    /* C-s */
        tty.c_cc[VSUSP] = 26;    /* C-z */

#ifdef __linux__
        /* use line discipline 0 */
        tty.c_line = 0;
#endif

        /* Make it be sane */
#ifndef CRTSCTS
# define CRTSCTS 0
#endif
        /* added CRTSCTS to fix Debian bug 528560 */
        tty.c_cflag &= CBAUD | CBAUDEX | CSIZE | CSTOPB | PARENB | PARODD | CRTSCTS;
        tty.c_cflag |= CREAD | HUPCL | CLOCAL;

        /* input modes */
        tty.c_iflag = ICRNL | IXON | IXOFF;

        /* output modes */
//	tty.c_oflag = OPOST | ONLCR;
        tty.c_oflag = OPOST | OCRNL;

        /* local modes */
        tty.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN;

        tcsetattr_stdin_TCSANOW(&tty);
    }

    int pm_tiny_server_t::save_proc_to_cfg() {
        const std::string &cfg_path = this->pm_tiny_prog_cfg_file;
        std::vector<prog_cfg_t> prog_cfgs;

        std::for_each(this->pm_tiny_progs.begin(), this->pm_tiny_progs.end(),
                      [&prog_cfgs](const prog_ptr_t &p) {
                          prog_cfg_t prog_cfg;
                          prog_cfg.executable = p->executable;
                          prog_cfg.args = p->args;
                          prog_cfg.cwd = p->work_dir;
                          prog_cfg.name = p->name;
                          prog_cfg.kill_timeout_s = p->kill_timeout_sec;
                          prog_cfg.run_as = p->run_as;
                          prog_cfg.envs = p->envs;
                          prog_cfg.depends_on = p->depends_on;
                          prog_cfg.daemon = p->daemon;
                          prog_cfg.start_timeout = p->start_timeout;
                          prog_cfg.failure_action = p->failure_action;
                          prog_cfg.heartbeat_timeout = p->heartbeat_timeout;
                          prog_cfg.env_vars = p->env_vars;
                          prog_cfg.oom_score_adj = p->oom_score_adj;
                          prog_cfg.pty = p->use_pty;
                          prog_cfg.restart_delay_ms = p->restart_config.delay_ms;
                          prog_cfg.restart_max_delay_ms = p->restart_config.max_delay_ms;
                          prog_cfg.restart_window_ms = p->restart_config.window_ms;
                          prog_cfg.restart_max_attempts = p->restart_config.max_attempts;
                          prog_cfg.restart_reset_after_ms = p->restart_config.reset_after_ms;
                          prog_cfgs.push_back(prog_cfg);

                      });
        return save_prog_cfg(prog_cfgs, cfg_path, this->pm_tiny_app_environ_dir);
    }

    bool pm_tiny_server_t::begin_save_proc_to_cfg(std::string &error) {
        const std::string cfg_path = this->pm_tiny_prog_cfg_file;
        const std::string env_path = this->pm_tiny_app_environ_dir;
        std::vector<prog_cfg_t> prog_cfgs;
        prog_cfgs.reserve(pm_tiny_progs.size());
        for (const auto &p : pm_tiny_progs) {
            prog_cfg_t cfg;
            cfg.executable = p->executable;
            cfg.args = p->args;
            cfg.cwd = p->work_dir;
            cfg.name = p->name;
            cfg.kill_timeout_s = p->kill_timeout_sec;
            cfg.run_as = p->run_as;
            cfg.envs = p->envs;
            cfg.depends_on = p->depends_on;
            cfg.daemon = p->daemon;
            cfg.start_timeout = p->start_timeout;
            cfg.failure_action = p->failure_action;
            cfg.heartbeat_timeout = p->heartbeat_timeout;
            cfg.env_vars = p->env_vars;
            cfg.oom_score_adj = p->oom_score_adj;
            cfg.pty = p->use_pty;
            cfg.restart_delay_ms = p->restart_config.delay_ms;
            cfg.restart_max_delay_ms = p->restart_config.max_delay_ms;
            cfg.restart_window_ms = p->restart_config.window_ms;
            cfg.restart_max_attempts = p->restart_config.max_attempts;
            cfg.restart_reset_after_ms = p->restart_config.reset_after_ms;
            prog_cfgs.push_back(std::move(cfg));
        }
        if (!validate_prog_cfg_working_directories(prog_cfgs, error)) return false;
        if (!persistence.submit([prog_cfgs = std::move(prog_cfgs), cfg_path, env_path]() {
            persistence_result result;
            result.code = save_prog_cfg(prog_cfgs, cfg_path, env_path, result.message);
            return result;
        })) {
            error = "persistence operation busy";
            return false;
        }
        error.clear();
        return true;
    }

    bool pm_tiny_server_t::poll_save_proc_to_cfg(persistence_result &result) {
        return persistence.poll(result);
    }

    bool pm_tiny_server_t::persistence_busy() const {
        return persistence.busy();
    }

    void pm_tiny_server_t::wait_for_persistence() {
        persistence.wait();
    }

    void pm_tiny_server_t::restart_startfailed() {
        for (auto &prog: pm_tiny_progs) {
            if (prog->instance.pid == -1
                && prog->state == PM_TINY_PROG_STATE_STARTUP_FAIL) {
                auto retv = spawn_prog(*prog);
                if (retv == -1) {
                    continue;
                }
                prog->init_prog_log();
            }
        }
    }

    proglist_t pm_tiny_server_t::spawn0(proglist_t &start_progs) {
        proglist_t fail_progs;
        std::stringstream ss;
        ss<<"[";
        for (auto &prog: start_progs) {
            ss<<prog->name<<" ";
            if (prog->instance.pid == -1) {
                auto retv = spawn_prog(*prog);
                if (retv == -1) {
                    fail_progs.push_back(prog);
                    flag_startup_fail(prog);
                    continue;
                }
                prog->init_prog_log();
            }
        }
        ss<<"]";
        PM_TINY_DLOG_DEBUG("start:%s",ss.str().c_str());
        return fail_progs;
    }

    void pm_tiny_server_t::spawn1(proglist_t &started_progs) {
        std::stringstream ss;
        for (auto p: started_progs) {
            ss << p->name << ",";
        }
        auto info = ss.str();
        if (!info.empty()) {
            info.erase(info.end() - 1);
        }
        PM_TINY_DLOG_DEBUG("trigger node:%s", info.c_str());
        std::vector<std::string> ready_names;
        for (auto p : started_progs) {
            const auto unlocked = dependency_runtime_.mark_ready(p->name);
            ready_names.insert(ready_names.end(), unlocked.begin(), unlocked.end());
        }
        auto start_progs = progs_from_names(ready_names);
        if (start_progs.empty()) {
            PM_TINY_DLOG_DEBUG("DAG next start empty");
            return;
        }
        this->spawn0(start_progs);
    }

    void pm_tiny_server_t::spawn() {
        for (auto &p: pm_tiny_progs) {
            p->state = PM_TINY_PROG_STATE_WAITING_START;
        }
        dependency_runtime_.reset(dependency_graph_);
        proglist_t start_progs = progs_from_names(dependency_runtime_.request_all());
        spawn0(start_progs);
    }

    void pm_tiny_server_t::close_fds() {
        for (auto &prog_info: pm_tiny_progs) {
            prog_info->close_fds(lmkdFd);
        }
    }

    int pm_tiny_server_t::real_spawn_prog(pm_tiny::prog_info_t &prog) {
        int tmp_errno;
        prog.last_start_error.clear();
        passwd_t target_user;
        const bool change_identity = !prog.run_as.empty();
        const bool privileged = geteuid() == 0;
        if (change_identity) {
            if (get_uid_from_username(prog.run_as.c_str(), target_user) == -1) {
                PM_TINY_DLOG_ERROR_ERRNO("resolve user `%s`", prog.run_as.c_str());
                return -1;
            }
            if (!privileged &&
                (target_user.pw_uid != geteuid() || target_user.pw_gid != getegid())) {
                errno = EPERM;
                PM_TINY_DLOG_ERROR("non-root daemon cannot run `%s` as user `%s` (uid=%u gid=%u)",
                                   prog.name.c_str(), prog.run_as.c_str(),
                                   static_cast<unsigned>(target_user.pw_uid),
                                   static_cast<unsigned>(target_user.pw_gid));
                return -1;
            }
        }
        std::vector<gid_t> target_groups;
        if (change_identity && privileged) {
            int count = 16;
            target_groups.resize(count);
            if (getgrouplist(target_user.pw_name.c_str(), target_user.pw_gid, target_groups.data(), &count) < 0) {
                target_groups.resize(count);
                if (getgrouplist(target_user.pw_name.c_str(), target_user.pw_gid, target_groups.data(), &count) < 0) {
                    prog.last_start_error = "cannot resolve supplementary groups for " + target_user.pw_name;
                    errno = EINVAL;
                    return -1;
                }
            }
            target_groups.resize(count);
        }
        const auto environment = compose_launch_environment(
            prog.envs, prog.env_vars, nullptr, false);
        std::string resolved_cwd;
        if (!resolve_working_directory(prog.work_dir, resolved_cwd, prog.last_start_error)) {
            PM_TINY_DLOG_ERROR("cannot start `%s`: %s", prog.name.c_str(), prog.last_start_error.c_str());
            return -1;
        }
        const auto executable = resolve_executable(prog, environment, resolved_cwd);
        if (executable.empty()) {
            errno = ENOENT;
            prog.last_start_error = "executable does not exist or is not executable: " + prog.executable;
            PM_TINY_DLOG_ERROR("resolve executable `%s` using target PATH failed", prog.executable.c_str());
            return -1;
        }

        pm_tiny::child_launch_context launch;
        if (launch.prepare(prog.use_pty) == -1) {
            tmp_errno = errno;
            PM_TINY_DLOG_ERROR_ERRNO("%s", prog.use_pty ? "create pty" : "pipe");
            errno = tmp_errno;
            return -1;
        }
        /* Careful: don't be affected by a signal in vforked child */
        signal_mask_guard signal_mask;
        if (!signal_mask.block_all()) {
            tmp_errno = errno;
            PM_TINY_DLOG_ERROR_ERRNO("block signals before fork");
            launch.close_all();
            errno = tmp_errno;
            return -1;
        }
        std::vector<char *> envp;
        envp.reserve(environment.size() + 5);
        std::string app_id_env = PM_TINY_APP_NAME "=";
        app_id_env += prog.name;
        std::string home_dir_env = PM_TINY_HOME "=";
        home_dir_env += this->pm_tiny_home_dir;
        std::string socket_path = PM_TINY_SOCK_FILE "=";
        socket_path += this->pm_tiny_sock_file;
        std::string uds_an = PM_TINY_UDS_ABSTRACT_NAMESPACE "=";
        if (this->uds_abstract_namespace) {
            uds_an += "1";
        } else {
            uds_an += "0";
        }
        envp.push_back(const_cast<char *>(app_id_env.c_str()));
        envp.push_back(const_cast<char *>(home_dir_env.c_str()));
        envp.push_back(const_cast<char *>(socket_path.c_str()));
        envp.push_back(const_cast<char *>(uds_an.c_str()));
        for (const auto &env : environment) envp.push_back(const_cast<char *>(env.c_str()));
        envp.push_back(nullptr);
        std::vector<char *> argv;
        argv.reserve(prog.args.size() + 2);
        argv.push_back(const_cast<char *>(prog.executable.c_str()));
        for (const auto &arg : prog.args) argv.push_back(const_cast<char *>(arg.c_str()));
        argv.push_back(nullptr);
        pid_t pid = fork();
        if (pid < 0) {
            tmp_errno = errno;
            signal_mask.restore();
            PM_TINY_DLOG_ERROR_ERRNO("fork");
            launch.close_all();
            errno = tmp_errno;
            return -1;
        }
        if (pid > 0) {
            launch.close_parent_ends();
            signal_mask.restore();
            prog.instance.begin(pid);
            std::string tree_reason;
            if (!this->process_tree->attach(pid, prog.instance.tree, tree_reason)) {
                PM_TINY_DLOG_ERROR("attach `%s` to process tree failed: %s", prog.name.c_str(), tree_reason.c_str());
                launch.close_all();
                kill(pid, SIGKILL);
                pm_tiny::safe_waitpid(pid, nullptr, 0);
                prog.instance.reset_failed_start();
                errno = EPERM;
                return -1;
            }
            if (prog.instance.tree.mode == process_tree_mode::process_group &&
                this->process_tree->effective_mode() == process_tree_mode::cgroup) {
                PM_TINY_DLOG_INFO("`%s` process tree degraded to process_group: %s", prog.name.c_str(), tree_reason.c_str());
            }
            prog.process_tree_backend = process_tree_mode_name(prog.instance.tree.mode);
            prog.process_tree_degraded = !tree_reason.empty();
            prog.process_tree_degradation_reason = tree_reason;
            if (prog.memory_limit_kb > 0) {
                prog.memory_limit_enforced = false;
                prog.memory_limit_degraded_reason.clear();
                if (prog.instance.tree.mode == process_tree_mode::cgroup) {
                    const std::string memory_max_path = prog.instance.tree.cgroup_path + "/memory.max";
                    std::ofstream memory_max(memory_max_path);
                    const long long limit_bytes = static_cast<long long>(prog.memory_limit_kb) * 1024LL;
                    if (memory_max && (memory_max << limit_bytes) && memory_max.flush()) {
                        prog.memory_limit_enforced = true;
                        prog.cgroup_oom_kill_baseline = read_cgroup_oom_kill_count(prog.instance.tree.cgroup_path);
                        PM_TINY_DLOG_INFO("`%s` memory limit %d KiB enforced via cgroup",
                                          prog.name.c_str(), prog.memory_limit_kb);
                    } else {
                        prog.memory_limit_degraded_reason = "failed to write cgroup memory.max";
                        PM_TINY_DLOG_ERROR("`%s` failed to write `%s`; memory limit degraded to monitoring only",
                                           prog.name.c_str(), memory_max_path.c_str());
                    }
                } else {
                    prog.memory_limit_degraded_reason = "process_group backend does not support memory limits";
                    PM_TINY_DLOG_INFO("`%s` memory limit unavailable on process_group backend; monitoring only",
                                      prog.name.c_str());
                }
            }
            ssize_t gate_write = pm_tiny::safe_write(launch.gate[1], "1", 1);
            close(launch.gate[1]); launch.gate[1] = -1;
            if (gate_write != 1) {
                kill(pid, SIGKILL);
                pm_tiny::safe_waitpid(pid, nullptr, 0);
                close(launch.exec_status[0]); launch.exec_status[0] = -1;
                this->process_tree->cleanup(prog.instance.tree);
                prog.instance.reset_failed_start();
                return -1;
            }
            child_launch_failure child_failure;
            pollfd exec_poll{launch.exec_status[0], POLLIN | POLLHUP, 0};
            int poll_result;
            do { poll_result = poll(&exec_poll, 1, 10000); } while (poll_result < 0 && errno == EINTR);
            if (poll_result == 0) {
                kill(pid, SIGKILL);
                pm_tiny::safe_waitpid(pid, nullptr, 0);
                this->process_tree->cleanup(prog.instance.tree);
                prog.instance.reset_failed_start();
                close(launch.exec_status[0]); launch.exec_status[0] = -1;
                errno = ETIMEDOUT;
                PM_TINY_DLOG_ERROR("`%s` exec handshake timed out after 10 seconds", prog.name.c_str());
                return -1;
            }
            ssize_t exec_status = poll_result < 0 ? -1 :
                read_child_launch_failure(launch.exec_status[0], child_failure);
            close(launch.exec_status[0]); launch.exec_status[0] = -1;
            if (exec_status < 0) {
                const int read_error = errno;
                kill(pid, SIGKILL);
                pm_tiny::safe_waitpid(pid, nullptr, 0);
                this->process_tree->cleanup(prog.instance.tree);
                prog.instance.reset_failed_start();
                errno = read_error;
                return -1;
            }
            if (exec_status > 0) {
                pm_tiny::safe_waitpid(pid, nullptr, 0);
                this->process_tree->cleanup(prog.instance.tree);
                prog.instance.reset_failed_start();
                errno = child_failure.error;
                prog.last_start_error = child_launch_error_message(prog, child_failure);
                PM_TINY_DLOG_ERROR_ERRNO("`%s` startup fail", prog.name.c_str());
                return -1;
            }
            launch.release_parent_streams(prog.rpipefd[0], prog.rpipefd[1]);
            prog.last_startup_ms = pm_tiny::time::gettime_monotonic_ms();
            prog.heartbeat_action_due_ms = 0;
            if (lmkdFd) {
                lmk_procprio(this->lmkdFd.fd_, pid, get_uid_by_pid(pid), prog.oom_score_adj);
            }
            PM_TINY_DLOG_INFO("startup `%s` pid:%d\n", prog.name.c_str(), pid);
        } else {
            launch.close_child_ends();
            const pid_t expected_parent = getppid();
            auto child_fail = [&](child_launch_stage stage, int error) {
                const child_launch_failure failure{static_cast<int>(stage), error};
                (void)pm_tiny::safe_write(launch.exec_status[1], &failure, sizeof(failure));
                _exit(112);
            };
            char gate = 0;
            while (read(launch.gate[0], &gate, 1) < 0 && errno == EINTR) {}
            close(launch.gate[0]); launch.gate[0] = -1;
            /* Reset signal handlers that were set by the parent process */
            reset_sighandlers_and_unblock_sigs();
            /* Create a new session and make ourselves the process group leader */
            if (setsid() == -1) child_fail(child_launch_stage::process_setup, errno);
            if (!prog.use_pty) {
                int null_fd = open("/dev/null", O_RDWR);
                dup2(null_fd, STDIN_FILENO);
                dup2(launch.stdout_pipe[1], STDOUT_FILENO);
                dup2(launch.stderr_pipe[1], STDERR_FILENO);
                close(null_fd);
                close(launch.stdout_pipe[1]); launch.stdout_pipe[1] = -1;
                close(launch.stderr_pipe[1]); launch.stderr_pipe[1] = -1;
            } else {
                int pty_fd = open(launch.pty.slave_name, O_RDWR | O_CLOEXEC);
                if (pty_fd >= 0) {
                    dup2(pty_fd, STDIN_FILENO);
                    dup2(pty_fd, STDOUT_FILENO);
                    dup2(pty_fd, STDERR_FILENO);
                    close(pty_fd);
                    set_sane_term();
                } else {
                    child_fail(child_launch_stage::standard_streams, errno);
                }
            }
            int rc;
//            rc = pm_tiny::set_sigaction(SIGPIPE, SIG_DFL);
//            if (rc == -1) {
//            }
            if (change_identity && privileged) {
                rc = setgroups(target_groups.size(), target_groups.data());
                if (rc == -1) child_fail(child_launch_stage::identity, errno);
                rc = setresgid(target_user.pw_gid, target_user.pw_gid, target_user.pw_gid);
                if (rc == -1) child_fail(child_launch_stage::identity, errno);
                rc = setresuid(target_user.pw_uid, target_user.pw_uid, target_user.pw_uid);
                if (rc == -1) child_fail(child_launch_stage::identity, errno);
            }
            if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1)
                child_fail(child_launch_stage::process_setup, errno);
            if (getppid() != expected_parent) child_fail(child_launch_stage::process_setup, EPIPE);
            if (!prog.work_dir.empty()) {
                rc = chdir(prog.work_dir.c_str());
                if (rc == -1) {
                    child_fail(child_launch_stage::working_directory, errno);
                }
            }
            execve(executable.c_str(), argv.data(), envp.data());
            child_fail(child_launch_stage::executable, errno);
        }

        prog.state = PM_TINY_PROG_STATE_STARTING;
        return 0;
    }

    prog_ptr_t pm_tiny_server_t::find_prog(int pid) {
        auto iter = std::find_if(this->pm_tiny_progs.begin(), this->pm_tiny_progs.end(),
                                 [&pid](const prog_ptr_t &p) {
                                     return p->instance.pid == pid;
                                 });
        if (iter == this->pm_tiny_progs.end()) {
            return nullptr;
        }
        return *iter;
    }

    int pm_tiny_server_t::spawn_prog(pm_tiny::prog_info_t &prog) {
        return real_spawn_prog(prog);
    }

    void pm_tiny_server_t::trigger_DAG_traversal_next_node(const prog_ptr_t &prog) {
        if (prog->state == PM_TINY_PROG_STATE_WAITING_START) {
            dependency_runtime_.mark_idle(prog->name);
        }
    }

    prog_ptr_t pm_tiny_server_t::find_prog(const std::string &name) const {
        const auto found = std::find_if(pm_tiny_progs.begin(), pm_tiny_progs.end(), [&](prog_ptr_t prog) {
            return prog->name == name;
        });
        return found == pm_tiny_progs.end() ? nullptr : *found;
    }

    proglist_t pm_tiny_server_t::progs_from_names(const std::vector<std::string> &names) const {
        proglist_t result;
        for (const auto &name : names) {
            auto prog = find_prog(name);
            if (prog != nullptr) result.push_back(prog);
        }
        return result;
    }

    bool pm_tiny_server_t::rebuild_dependency_graph(const proglist_t &progs, std::string &error_message) {
        dependency_graph graph;
        const auto values = std::vector<prog_ptr_t>(progs.begin(), progs.end());
        if (!build_prog_dependency_graph(values, graph, error_message)) return false;
        dependency_graph_ = std::move(graph);
        dependency_runtime_.reset(dependency_graph_);
        for (const auto prog : pm_tiny_progs) {
            if (prog->state == PM_TINY_PROG_STATE_RUNING) dependency_runtime_.mark_ready(prog->name);
        }
        return true;
    }

    std::vector<std::string> pm_tiny_server_t::dependency_dependents(const std::string &name) const {
        std::vector<std::string> result;
        const auto id = dependency_graph_.find(name);
        if (id == dependency_graph::npos) return result;
        for (const auto dependent : dependency_graph_.dependents(id))
            result.push_back(dependency_graph_.name(dependent));
        return result;
    }

    void pm_tiny_server_t::remove_prog(prog_ptr_t &prog) {
        pm_tiny_progs.remove(prog);
        pm_tiny::delete_prog(prog);
        prog = nullptr;
        std::string error_message;
        if (!rebuild_dependency_graph(pm_tiny_progs, error_message))
            PM_TINY_DLOG_ERROR("failed to rebuild dependency graph after delete: %s", error_message.c_str());
    }

    void pm_tiny_server_t::flag_startup_fail(prog_ptr_t &prog) {
        const auto failure = dependency_runtime_.mark_failed(prog->name);
        prog->state = PM_TINY_PROG_STATE_STARTUP_FAIL;
        for (const auto &name : failure.blocked) {
            auto blocked = find_prog(name);
            if (blocked != nullptr) blocked->state = PM_TINY_PROG_STATE_BLOCKED;
        }
    }

    void pm_tiny_server_t::show_prog_depends_info() const {
        if (this->pm_tiny_progs.empty()) {
            PM_TINY_DLOG_DEBUG("progs empty");
        } else {
            std::stringstream ss;
            for (const auto id : dependency_graph_.topological_order()) {
                ss << dependency_graph_.name(id) << " : ";
                const auto &dependencies = dependency_graph_.dependencies(id);
                for (std::size_t i = 0; i < dependencies.size(); ++i) {
                    if (i != 0) ss << ",";
                    ss << dependency_graph_.name(dependencies[i]);
                }
                ss << std::endl;
            }
            PM_TINY_DLOG_INFO("depends:\n%s", ss.str().c_str());
        }
    }

    void pm_tiny_server_t::request_quit() {
        if (is_exiting()) {
            return;
        }
        this->server_exit = 1;
        std::vector<prog_ptr_t> stop_order;
        stop_order.reserve(this->pm_tiny_progs.size());
        for (const auto id : dependency_graph_.reverse_topological_order()) {
            auto prog = find_prog(dependency_graph_.name(id));
            if (prog != nullptr) stop_order.push_back(prog);
        }
        // A valid runtime graph contains every program. Keep a defensive fallback for
        // partially initialized shutdown paths so no managed process is skipped.
        for (auto prog : this->pm_tiny_progs) {
            if (std::find(stop_order.begin(), stop_order.end(), prog) == stop_order.end())
                stop_order.push_back(prog);
        }
        for (auto prog : stop_order) {
            PM_TINY_DLOG_INFO("dependency shutdown request `%s`", prog->name.c_str());
            prog->reset_restart_policy();
            if (prog->instance.pid != -1) {
                prog->async_kill_prog();
                prog->execute_penddingtasks(*this);
            }
            if (prog->state == PM_TINY_PROG_STATE_WAITING_START) {
                prog->state = PM_TINY_PROG_STATE_NO_RUN;
            }
        }
    }

    void pm_tiny_server_t::swap_reload_config() {
        this->pm_tiny_progs = std::move(this->reload_config->pl_);
        this->dependency_graph_ = std::move(this->reload_config->graph_);
        this->dependency_runtime_.reset(this->dependency_graph_);
        this->reload_config.reset();
        pm_tiny::lifecycle_event reload_event;
        reload_event.kind = pm_tiny::lifecycle_event_kind::config_applied;
        reload_event.detail = "reload";
        record_lifecycle_event(*this, std::move(reload_event));
    }

    bool pm_tiny_server_t::is_reloading() const {
        return server_exit != 0 && reload_config != nullptr;
    }

    bool pm_tiny_server_t::is_exiting() const {
        return this->server_exit != 0;
    }

    static bool xx_kill_1(prog_ptr_t &p, int signo) {
        bool find = false;
        if (p->instance.pid != -1 || !p->is_tree_empty()) {
            find = true;
            p->signal_tree(signo);
        }
        return find;
    }

    bool xx_wait_1(prog_ptr_t &p, int options) {
        bool find = false;
        if (p->instance.pid == -1) return !p->is_tree_empty();
        if (p->instance.pid != -1) {
            int wstatus;
            int rc = pm_tiny::safe_waitpid(p->instance.pid, &wstatus, options);
            if (rc == p->instance.pid) {
                p->last_wstatus = wstatus;
                p->has_last_exit = true;
                p->last_exit_time_unix_ms = pm_tiny::current_unix_time_millis();
                p->instance.pid = -1;
                p->state = PM_TINY_PROG_STATE_STOPED;
            } else {
                find = true;
            }
        }
        return find;
    };
    void pm_tiny_server_t::kill_all_prog() {
        proglist_t &progs = this->pm_tiny_progs;
        if (progs.empty())return;
        auto xx_kill = [](proglist_t &progs, int signo) {
            bool find = false;
            for (auto iter = std::begin(progs); iter != std::end(progs); iter++) {
                auto p = *iter;
                auto f = xx_kill_1(p, signo);
                find = f || find;
            }
            return find;
        };
        auto xx_wait = [](proglist_t &progs, int options) {
            bool find = false;
            for (auto iter = std::begin(progs); iter != std::end(progs); iter++) {
                auto p = *iter;
                auto f = xx_wait_1(p, options);
                find = f || find;
            }
            return find;
        };
        bool find = xx_kill(progs, SIGTERM);
        if (find) {
            auto max_iter = std::max_element(progs.begin(), progs.end(),
                                             [](const prog_ptr_t &p1, const prog_ptr_t &p2) {
                                                 return p1->kill_timeout_sec < p2->kill_timeout_sec;
                                             });
            auto kill_timeout_sec = (*max_iter)->kill_timeout_sec;
            pm_tiny::sleep_waitfor(kill_timeout_sec, [&]() {
                find = xx_wait(progs, WNOHANG);
                return !find;
            });
            if (find) {
                PM_TINY_DLOG_DEBUG("force kill");
                xx_kill(progs, SIGKILL);
                pm_tiny::sleep_waitfor(1, [&]() {
                    find = xx_wait(progs, 0);
                    return !find;
                });
            }
        }
        std::for_each(std::begin(progs), std::end(progs),
                      [&](prog_ptr_t &prog) {
                          prog->close_fds(this->lmkdFd);
                          prog->tree_controller->cleanup(prog->instance.tree);
                          prog->set_state(PM_TINY_PROG_STATE_STOPED);
                      });
    }
}
