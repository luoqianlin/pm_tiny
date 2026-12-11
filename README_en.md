<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/pm-tiny-logo-dark.svg">
  <img src="images/pm-tiny-logo.svg" alt="PM_Tiny" width="640">
</picture>

# PM_Tiny

[简体中文](README.md) | English

PM_Tiny is a lightweight cross-platform process supervisor for embedded devices and edge nodes. It reliably starts, monitors, stops, and recovers a set of local applications with dependency relationships.

It consists of the `pm_tiny` daemon and a command-line client: Linux and Windows use `pm`, while Android uses `pm2` to avoid conflicting with the platform's `/system/bin/pm` package manager.

## Core Capabilities

- **Dependency orchestration**: Validate DAGs, start in stable topological order, block downstream nodes after dependency failures, and resume them after recovery.
- **Automatic recovery**: Crash restart, exponential backoff, bounded restart windows, ready/tick heartbeats, and startup/heartbeat timeouts.
- **Whole process-tree termination**: Linux/Android use cgroup v2 with process-group fallback; Windows uses Job Objects.
- **Local IPC**: Linux/Android use Unix Domain Sockets and Windows uses named pipes, all carrying binary protocol v3.
- **Observable CLI**: Adaptive tables, JSON status, dependency graphs, inspection, log streaming, and actionable connection diagnostics.
- **Offline deployment**: A C++14/CMake project with pinned bundled dependencies for disconnected device build environments.

## Architecture

```mermaid
flowchart LR
    CLI[pm / Android pm2] -->|local IPC v3| Daemon[pm_tiny]
    Daemon --> DAG[Dependency graph and startup state]
    Daemon --> Runtime[Monitoring and recovery]
    Runtime --> Apps[Managed applications and descendants]
    Apps -->|ready / tick| Daemon
```

`pm_tiny` owns configuration, dependency state, and runtime state. The CLI only queries or controls it through local IPC. The core opens no HTTP port and does not act as a container orchestrator or full init system.

## Quick Start (Linux)

```bash
git clone <repository-url> pm_tiny
cd pm_tiny

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target pm_tiny pm

./build/pm_tiny &
./build/pm start demo --no-daemon --no-pty -- /usr/bin/sleep 300
./build/pm list
./build/pm graph
./build/pm stop demo
./build/pm delete demo
./build/pm quit
```

The default runtime directory is `~/.pm_tiny`, with process definitions in `~/.pm_tiny/prog.yaml`. On production Ubuntu hosts, run `sudo make install_ubuntu` to install the systemd service.

## Platform Support

| Platform | Status | CLI | Process-tree backend | Build/deployment entry |
| --- | --- | --- | --- | --- |
| Linux | Stable | `pm` | cgroup v2 / process group | `make build` or CMake |
| Android | Supported | `pm2` | cgroup v2 / process group | Android NDK CMake; installed as `bin/pm2` |
| Windows | Usable, still evolving | `pm.exe` | Job Object | VS 2022 MSVC; see [Windows status](docs/windows_port_status.md) |
| Hi3559A / AX620A | Cross-build support | `pm` | Platform Linux capabilities | [`toolchains/`](toolchains) |

The Android CMake target remains named `pm`, so build it with `cmake --build <dir> --target pm`; the generated and installed device binary is `pm2`. This name only avoids the Android system command and is unrelated to the Node.js PM2 project.
Android builds statically link libc++, so binaries do not depend on `libc++_shared.so`.

## Command Reference

| Command | Description |
| --- | --- |
| `pm list [--wide\|--json] [--no-color]` | Show runtime status; replace `pm` with `pm2` on Android. |
| `pm graph [name] [--json\|--dot]` | Show the full DAG or a focused upstream/downstream subgraph. |
| `pm start <name> [--log]` | Start an existing definition. |
| `pm start <name> [options] -- <executable> [args...]` | Dynamically add and start a runtime definition on all three platforms. |
| `pm start <name>` | Start a configured process and its dependency closure. |
| `pm stop\|restart\|delete <name>` | Stop, restart, or remove a process. |
| `pm log <name> [--history]` / `pm inspect <name>` | Follow a running generation or show the final cached generation of a stopped process; inspect configuration and runtime details. |
| `pm info [--json]` | Inspect daemon configuration, runtime, and health. |
| `pm events [name] [--after EVENT_ID] [--json]` | Query lifecycle events and resume from an event ID cursor. |
| `pm wait <name> [--state STATE] [--generation N] [--timeout-ms N] [--interval-ms N] [--json]` | Wait for a process to reach a state and generation. |
| `pm capabilities --json` | Report supported features and data format versions. |
| `pm save` / `pm reload` | Persist current definitions or reload the configuration file. |
| `pm quit` / `pm version` | Stop the daemon or show its version. |

Dynamic `cwd` values are resolved and persisted as absolute paths. When `--cwd` is omitted, `pm start` uses its current directory. If that directory is later removed, a running process continues, while a later start or `pm save` reports the missing directory.

Use `pm --help` (`pm2 --help` on Android) for all options. `list --json`, `graph --json`, `info --json`, `events --json`, `wait --json`, and `capabilities --json` provide structured output for automation.

On Linux/Android, run a root `pm_tiny` daemon and let it switch identity directly, for example
`pm start task --user root -- /usr/local/bin/task`; interactive `sudo` is not supported. When `--user` is
omitted, the daemon uses the real UID of the CLI connection. Cross-user starts require an executable path and
remove inherited PATH, `SUDO_*`, and `LD_*`; restore required values explicitly with `--env`. Every UID/GID in
the daemon allowlist has full administrative control.

## Minimal Dependency Configuration

```yaml
- name: database
  cwd: /opt/app
  executable: ./database
  daemon: true
  pty: false

- name: api
  cwd: /opt/app
  executable: ./api
  daemon: true
  pty: false
  depends_on: [database]
  start_timeout: 10
  failure_action: restart
```

`api` starts only after `database` becomes ready. Configuration load, dynamic addition, and reload reject missing, self, duplicate, and cyclic dependencies. See [`examples/config/linux/prog.yaml`](examples/config/linux/prog.yaml) for more fields.

Per-program logging defaults to `split`, producing `<name>_stdout.log` and `<name>_stderr.log`; set `log_mode: combined` for `<name>.log`. Linux/Android and Windows share `log_dir`, `log_file_name`, `log_max_size_kb`, `log_archive_count`, and the `.1` newest-archive rotation rule. Log-file failures do not stop the managed process; `pm list --json` and `pm inspect` expose degradation, dropped bytes, retry delay, and effective paths. Removed Windows log aliases are rejected.

All three platforms use `pm_tiny.yaml` for daemon settings and `pm_tiny_prog_cfg_file` to select
`prog.yaml`. Daemon logging uses `pm_tiny_log_file`, `pm_tiny_app_log_dir`,
`pm_tiny_app_environ_dir`, `pm_tiny_log_level`, `pm_tiny_log_max_size_kb`, and
`pm_tiny_log_archive_count`, with precedence CLI, environment, configuration, then built-in defaults.
Windows supports `PM_TINY_HOME`: `%USERPROFILE%\.pm_tiny` for foreground use and
`%ProgramData%\pm_tiny` for SCM installations. See
[`docs/daemon_configuration.md`](docs/daemon_configuration.md). Windows release validation uses only
VS 2022/MSVC x64.

## Build and Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPM_TINY_BUILD_TESTS=ON
cmake --build build
cmake -E chdir build ctest --output-on-failure
cmake --install build
```

- Ubuntu systemd: `sudo make install_ubuntu`
- Windows SCM: [`scripts/windows/`](scripts/windows)
- Android device regression: [`scripts/test_android_process_tree.sh`](scripts/test_android_process_tree.sh), [`scripts/test_android_restart_policy.sh`](scripts/test_android_restart_policy.sh), [`scripts/test_android_dependency_graph.sh`](scripts/test_android_dependency_graph.sh)

## Documentation

- [Dependency graph and startup state](docs/dependency_graph.md)
- [Process-tree termination and Android constraints](docs/process_tree_termination.md)
- [IPC protocol v3](docs/protocol_v3.md)
- [Daemon arguments, environment, and paths](docs/daemon_configuration.md)
- [Windows port status and limitations](docs/windows_port_status.md)
- [Test platform: real cgroup/PTY, coverage, fuzzing, and release rollback](docs/testing_platform.md)
- [Project directory and test conventions](docs/project_structure.md)
- [Project direction, comparisons, and roadmap](docs/project_roadmap.md)
- [Benchmarks and project comparison](docs/benchmark.md)
- [Changelog](CHANGELOG.md)
- [Contributing](CONTRIBUTING.md)
- [Security policy](SECURITY.md)

PM_Tiny remains local-first, low-overhead, and offline deployable. It does not aim to replace systemd, Android init, or Windows SCM, and the core daemon will not embed a Web UI, cloud management plane, or container orchestration layer.

## License

PM_Tiny is released under the [Apache License 2.0](LICENSE). Bundled third-party dependencies retain their respective licenses.
