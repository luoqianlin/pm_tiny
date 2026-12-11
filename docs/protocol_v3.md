# PM_Tiny 本地 IPC 协议（v3）

## 适用范围

Linux 版 `pm`、Android 版 `pm2`、`pm_tiny` 和 `pm_sdk` 使用 Unix Domain `SOCK_STREAM` 通信。协议 v3 是固定长度头部的二进制协议，不使用 JSON、HTTP 或换行分帧。Android 客户端只改变安装文件名以避开系统 `/system/bin/pm`，协议和 CMake target 仍与 Linux 客户端相同。

Linux daemon 使用 standalone Asio 调度 UDS、客户端 session 和子进程输出管道；CLI 日志等待和 Linux/Windows SDK 也复用 Asio 传输。协议编解码仍由 `protocol_v3` 独立完成，因此传输层不依赖一次读取对应一帧。

socket 地址由 `PM_TINY_SOCK_FILE` 或 `pm_tiny.yaml` 配置；`PM_TINY_UDS_ABSTRACT_NAMESPACE=1` 时使用 Linux abstract namespace。
daemon 同时最多保留 256 个控制 session；达到上限的新连接会立即关闭。文件系统 UDS 路径和 abstract
名称在 bind 前按 `sockaddr_un.sun_path` 的实际容量校验，超长配置不会被静默截断。

## 帧格式

每帧由 16 字节头部和 payload 组成：

| 偏移 | 长度 | 字段 | 编码 |
| ---: | ---: | --- | --- |
| 0 | 4 | magic | ASCII `PMT3` |
| 4 | 1 | version | `3` |
| 5 | 1 | flags | 位标志 |
| 6 | 2 | message_type | 大端 `u16` |
| 8 | 4 | request_id | 大端 `u32` |
| 12 | 4 | payload_len | 大端 `u32` |
| 16 | payload_len | payload | 二进制数据 |

payload 最大 4 MiB。TCP/UDS 流可能产生半包或粘包，接收端必须按 `payload_len` 重组，不能依赖一次 `read()` 对应一帧。
普通控制响应最多排队一个 4 MiB payload 加帧头。查询结果超出协议上限时返回普通错误响应。
Linux、Android 和 Windows 各允许最多 256 个并发控制会话。连接建立后 5 秒内必须收到首条完整请求，
后续请求从收到第一段开始也要在 5 秒内收齐。有待发送数据且连续 30 秒没有发送进展时关闭该会话。

整数使用大端序；字符串使用 `u32 大端长度 + UTF-8 字节`。长度必须非负、未溢出且不超过最大 payload。

flags：

- `0x01`：响应帧
- `0x02`：错误帧
- `0x04`：日志/数据流帧
- `0x08`：后续仍有分片

普通响应 payload 的开头固定为：

```text
i32 status_code
string message
```

成功码为 `0`，失败码为负数。响应必须回显请求的 `request_id`。

## 消息类型

| 类型 | 含义 |
| ---: | --- |
| `0x23` | ls |
| `0x24` | stop |
| `0x25` | start |
| `0x26` | save |
| `0x27` | delete |
| `0x28` | restart |
| `0x29` | version |
| `0x30` | show log |
| `0x31` | 应用 ready |
| `0x32` | 应用 tick |
| `0x33` | inspect |
| `0x34` | reload |
| `0x35` | quit |
| `0x36` | daemon info |
| `0x37` | 兼容旧客户端的 lifecycle events 查询 |
| `0x38` | 带 `event_id` 游标的 lifecycle events 查询 |

### `0x36` daemon info

`pm info`（Android 为 `pm2 info`）发送空 payload。成功响应在通用 `status_code` 和 `message`
后附带 `daemon_info_schema_version = 3` 及公共 daemon 快照，覆盖身份、运行模式、健康状态、最终配置、
IPC、日志、进程树和能力。该命令只读，不返回受管程序环境变量，也不替代 `pm inspect <name>`。

配置值的来源枚举为 `default`、`config_file`、`environment`、`command_line` 和 `derived`。
相对路径转换为最终路径时保留原始来源；由 home 补出的 PID、日志、程序配置、环境和 IPC 路径标记为
`derived`。数组、能力列表和来源映射均有数量上限；未知 schema、非法枚举、重复来源键、截断和尾随
payload 均作为协议错误拒绝。

`pm info --json` 的稳定顶层键为：

```text
schema_version, identity, runtime, events_persistence, config, ipc, logging, process_tree, capabilities
```

配置项以 `{value, source}` 表示，布尔、整数和数组保持原始 JSON 类型。旧 daemon 不认识 `0x36` 时
返回未知命令错误，不提供兼容层。

schema 2 在 runtime 的两个定义计数字段之后、配置路径字段之前增加
`u8 events_persistence_degraded`、`string events_persistence_error`、
`u64 events_persistence_failure_count`。JSON 的 `events_persistence` 对应
`degraded`、`last_error` 和 `failure_count`。初次打开或后续写入 `events.jsonl` 失败均标记降级；
写入成功后清除当前降级状态和错误，累计失败次数保留。内存事件环仍可查询。
`runtime.persistence_active` 仅表示配置保存任务正在执行，与事件文件健康状态无关。

schema 3 在配置来源映射之后追加 `u8 event_cursor`，只能为 0 或 1。读取 schema 2 的 daemon info 时，
客户端将该能力视为不支持。JSON 的 daemon info `capabilities.event_cursor` 和 `pm capabilities --json` 的
`features.event_cursor` 均由 daemon 报告，旧 daemon 会返回 `false`。

### `0x23` 进程列表

`0x23` 成功响应在通用的 `status_code` 和 `message` 后附带以下结构：

```text
i32 list_schema_version  // 当前为 6
i32 process_count
repeat process_count times:
  i64 pid                // 不可用时为 -1
  string name
  string cwd
  string executable
  i32 argument_count
  repeat argument_count times: string argument
  i32 restart_count
  i32 state_code
  i32 has_uptime         // 只能为 0 或 1
  i64 uptime_ms
  i32 has_rss            // 只能为 0 或 1
  i64 rss_kib
  i32 daemon             // 只能为 0 或 1
  i32 pty                // -1 不支持，0 关闭，1 开启
  i32 dependency_count
  repeat dependency_count times: string dependency
  i32 restart_pending                 // 只能为 0 或 1
  i64 restart_delay_remaining_ms
  i32 restart_attempts_in_window
  i32 restart_suppressed              // 只能为 0 或 1
  string restart_suppression_reason
  u64 generation
  i32 ready                            // 只能为 0 或 1
  i32 heartbeat_enabled                // 只能为 0 或 1
  i32 has_last_exit                    // 只能为 0 或 1
  string last_exit_reason              // exited/signaled/unknown；不可用时为空
  i32 last_exit_code                   // 退出码或信号编号
  string process_tree_backend          // cgroup/process_group/job_object
  i32 process_tree_degraded             // 只能为 0 或 1
  string process_tree_degradation_reason
  string config_source                  // file/runtime
  i32 log_degraded                      // 只能为 0 或 1
  u64 log_dropped_bytes
  string log_last_error
  i64 log_retry_remaining_ms
  i32 log_path_count
  repeat log_path_count times: string log_path
  i32 has_peak_rss                    // 只能为 0 或 1
  i64 peak_rss_kib
  i32 memory_breach_count             // 当前 generation 已触发的 breach 次数
```

列表 schema 版本独立于帧协议版本。当前升级直接替换了旧的 `0x23` 字段布局和 Windows 文本响应，不提供兼容回退；部署时必须同步替换 daemon 与 CLI，新旧版本不能混用。

`pm graph`/`pm dag` 不增加新的消息类型，而是请求同一 `0x23` 列表快照并在客户端构建只读依赖图。
因此其文本、JSON schema v1 和 DOT 输出属于 CLI 接口，不属于 daemon 二进制协议。

### `0x33` inspect

Linux/Android 和 Windows 使用相同的二进制 inspect 响应，不传输平台自行拼接的文本。成功响应在
通用 `status_code` 和 `message` 后附带：

```text
i32 inspect_schema_version             // 当前为 3
prog_cfg                               // 与 start request 相同的公共配置字段
i64 pid
u64 generation
i32 state_code
i32 restart_count
i32 ready
i32 heartbeat_enabled
i32 has_last_tick_age
i64 last_tick_age_ms
i32 has_uptime
i64 uptime_ms
i32 has_rss
i64 rss_kib
i32 pty                                // -1 不支持，0 关闭，1 开启
i32 restart_pending
i64 restart_delay_remaining_ms
i32 restart_attempts_in_window
i32 restart_suppressed
string restart_suppression_reason
i32 has_last_exit
i32 last_exit_reason                   // 0 none, 1 exited, 2 signaled, 3 unknown
i32 last_exit_code
string process_tree_backend
i32 process_tree_degraded
string process_tree_degradation_reason
string config_source
i32 log_degraded
u64 log_dropped_bytes
string log_last_error
i64 log_retry_remaining_ms
i32 log_path_count
repeat log_path_count times: string log_path
i32 has_peak_rss                       // 只能为 0 或 1
i64 peak_rss_kib
i32 memory_breach_count                 // 当前 generation 已触发的 breach 次数
i32 memory_limit_enforced               // 只能为 0 或 1
string memory_limit_degraded_reason
i32 recent_exit_count
repeat recent_exit_count times: crash_record
```

`crash_record` 的字段顺序为：`i64 time_unix_ms`、`u64 generation`、`i32 reason`、`i32 code`、
`i32 core_dumped`、`i64 uptime_ms`、`i32 restart_count`、`string annotation`。每个进程最多保留最近 8 条，
inspect 响应中的记录按时间从旧到新编码，CLI 展示时可反向显示。

availability 字段为 0 时，对应数值字段只是占位，不应解释为实际采样值。Windows 的 PTY 返回
`-1`，进程树后端返回 `job_object`；POSIX 可区分普通退出和 signal，Windows 返回 `exited` 及
`CreateProcessW` 进程退出码。CLI 在三个平台使用同一个 renderer，命令名称、字段顺序和字段语义一致。

### `0x25` start

start 使用共享 schema，不再传输待二次解析的命令字符串：

```text
i32 start_schema_version  // 当前为 2
i32 mode                  // 0 existing, 1 create
string name
prog_cfg                   // name/cwd/executable/args/完整公共配置
string[] inherited_env
i32 show_log
```

响应在通用 `status_code` 和 `message` 后附带：

```text
i32 start_schema_version
i32 result                // 0 started, 1 waiting, 2 blocked
i64 pid
string state
string[] blocked_by
string message
```

`prog_cfg` 自身 schema 当前为 3，在日志字段后编码 `memory_limit_kb`、`memory_threshold_kb`、`memory_threshold_samples` 和 `memory_check_interval_s`。所有计数均有界检查。新增或重排字段必须升级协议或内层 schema，不能静默改变布局。

### `0x37` events

请求 payload 为 `string name`（空字符串表示全部）和 `i32 limit`。响应在通用字段后附带 `u64 dropped`、
`i32 count` 及事件帧。daemon 内存环最多保留 1024 条，`<home>/events.jsonl` 以 1 MiB、2 个归档文件滚动落盘；
超出内存环的事件通过 `dropped` 计数报告。

此类型保留旧请求和响应布局，供既有客户端兼容使用。事件帧字段不含 `event_id`。

### `0x38` events query

`pm events` 使用此消息类型。请求依次为 `string name`、非负 `i32 limit`、`u64 after_event_id` 和可选的
`u8 has_cursor`（默认为 1）。空名称匹配所有进程。带 `--after` 时从严格大于游标的第一条匹配事件开始返回。
不带 `--after` 时发送 `after_event_id = 0`、`has_cursor = 0`，按原有行为返回最近的匹配事件。

成功响应在通用字段后依次为 `u64 dropped`、`u64 oldest_event_id`、`u64 latest_event_id`、`i32 count`、
事件帧及 `u8 cursor_expired`（0 或 1）。每个事件先编码 `u64 event_id`，随后沿用 `0x37` 事件布局。
`event_id` 在单次 daemon 运行期间严格递增，并写入 `events.jsonl`。daemon 重启后内存环重新建立，客户端应重新获取游标。

若全局事件环丢弃了 ID 大于所请求游标的事件，`cursor_expired` 为 1。客户端可以使用 `next_after`
继续查询。返回事件时它等于末条事件 ID。未返回事件时它等于输入游标。

`pm events` 的 JSON 输出顶层键为 `dropped`、`oldest_event_id`、`latest_event_id`、`cursor_expired`、
`next_after` 和 `events`，每个事件对象包含 `event_id`。人类可读事件列表也显示事件 ID。

### CLI agent 查询

`pm wait <name>` 由 CLI 按间隔请求 `0x23` 列表快照，不会阻塞 daemon 控制循环。默认等待 `online`，
默认超时 30000 ms，可用 `--state`、`--generation`、`--timeout-ms` 和 `--interval-ms` 调整条件。
`--json` 输出包含 `ok`、`name`、`state`、`pid`、`generation` 和 `elapsed_ms` 的结果对象，超时时包含
`error.code = "TIMEOUT"`，并以非零退出码结束。连接、发送、读取响应和两次轮询之间的等待共用这段时间。
成功和超时的 JSON 均写到标准输出。

`pm capabilities --json` 复用 `0x36` daemon info 响应，由 CLI 输出 agent 能力文档，包含协议和 schema
版本、命令、平台能力、事件游标及 `wait` 支持情况。它不增加新的 daemon 消息类型。

## 日志流

`0x30 log` 请求 payload 使用独立 schema；为便于旧 live 请求得到明确诊断，daemon 仍能读取只含名称的旧
payload，但当前 CLI 总是发送完整结构：

```text
string name
i32 log_request_schema_version       // 当前为 1
i32 mode                             // 0 live, 1 history
```

成功响应在通用字段后附带：

```text
i32 log_response_schema_version      // 当前为 1
i32 mode
u64 generation
i64 last_pid
i64 last_exit_time_unix_ms           // UTC Unix epoch；live 无已完成实例时为 0
string exit_reason                   // exited/signaled/unknown；不可用时为空
i32 exit_code
```

CLI 要求该元数据存在，缺少或 mode 不匹配视为客户端与 daemon 版本/能力不匹配，不通过额外 `list` 请求
预判状态。`pm log <name>` 对正在运行的 generation 从最近 64 KiB 开始并实时跟随；如果目标正处于
自动重启退避等待，则保持请求，等下一 generation 成功启动后再返回元数据并开始跟随，不回放上一代缓存。
等待期间被 stop/delete/reload、重启被抑制或下一代启动失败时返回错误。generation 结束时最终帧携带统一退出事件文本
`[pm_tiny] process \`<name>\` exited: pid=<pid> reason=<reason> code=<code>`，且不跨自动重启。活跃数据帧始终设置
`MORE`。每个客户端最多积压约 1 MiB 实时日志。实时订阅积压时，daemon 跳过该客户端的部分日志，并在输出中插入
`[pm_tiny] some live log output was skipped because the subscriber is too slow` 提示。
客户端读完积压后继续接收实时日志，进程退出时会收到最终帧。daemon 继续读取子进程管道并更新内存日志。
应用日志、daemon 日志、事件持久化和控制台输出使用独立的有界后台队列。应用日志写入队列限制为每代进程
1 MiB、总计 8 MiB，队列满时 `inspect` 会报告日志降级和丢弃字节数。事件落盘积压或失败通过
`info` 的 `events_persistence` 报告，内存中的生命周期事件仍可查询。

`pm log <name> --history` 仅接受 stopped/restart-waiting 且存在已完成 generation 的记录，先输出包含
generation、UTC 退出时间、PID、reason 和 code 的历史提示，再回放最后一代最多 64 KiB 缓存并立即结束；
不会合成实时退出事件。进程仍在运行、没有完成过 generation、记录已被 delete/reload 移除或 daemon 重启后
没有内存缓存时返回错误。退出事件只发送给当时的 live 订阅者，不写入历史 tail。

`start --log` 在目标实际启动后绑定其 generation。`restart --log` 必须等旧进程树完全终止且新 generation
成功启动后响应并绑定新实例，不回放旧 generation 缓存、终止尾部或旧 PID 退出事件；新实例启动失败时返回错误。

日志文件打开、写入或轮转失败不会阻止受管进程运行。未持久化字节计入 `log_dropped_bytes`，daemon 按 1/2/4/8/16/32/60 秒退避重试；恢复后只写入新数据，不回放已经丢失的数据。有效路径及降级状态通过 list v5 和 inspect v2 暴露。

## 应用 SDK

daemon 启动子进程时注入 `PM_TINY_APP_NAME`、`PM_TINY_SOCK_FILE` 和 `PM_TINY_UDS_ABSTRACT_NAMESPACE`。SDK 使用同一 socket 发送 `0x31` ready 和 `0x32` tick，payload 为应用名称字符串。

Linux/Android daemon 在 accept 后使用 `SO_PEERCRED` 验证本地调用方。daemon 自身有效 UID 始终允许，
其他身份必须列入 `pm_tiny_allowed_uids` 或 `pm_tiny_allowed_gids`；该校验同时适用于文件 socket 和
abstract socket。abstract socket 不具备文件权限边界，不能用 socket 路径权限替代 peer credential。
allowlist 是完整控制权限而不是只读权限：其中的调用方可以动态创建定义、指定 `--user root`、保存、
reload、删除定义或退出 daemon，因此只能加入完全可信的身份。
SDK 与 CLI 共用该入口；应用 UID 一旦进入 allowlist，也可以发送其他控制命令。
对于 ready/tick，身份 allowlist 只是连接前置条件：peer PID 还必须属于该应用当前 generation 的 cgroup
或进程组。无法确认成员关系、旧 generation、同 UID 的无关进程及伪造应用名称都会被拒绝并关闭连接。

SDK 4.0 在 Linux、Android 和 Windows 使用相同状态机：每个启用客户端创建一个 worker，ready/tick
各占一个固定合并槽，连接在发送之间持久复用。连接或发送失败后保留 pending，从 200 ms 开始指数
退避，最大 5 秒，IPC 稍后恢复时自动重连。析构或 close 会丢弃 pending、取消平台 I/O 并结束线程；
需要可靠退出时由调用方显式执行 `flush(timeout)`。发送成功只表示帧已写入 IPC，不代表 daemon 已处理。
公共接口及 C ABI 见 [sdk_4.md](sdk_4.md)。

## 错误处理

收到错误 magic、未知版本、非法 flags、超长 payload、截断头或截断 payload 时，连接必须被视为协议错误并关闭。未知业务命令返回错误响应，不应导致 daemon 崩溃。

## 配置持久化

`save` 会先在临时路径完整写出 YAML 和应用环境目录，再备份旧版本并替换两者；任一步失败都会恢复旧配置和旧环境目录。Linux/Android 环境 sidecar 为 `name.yaml`，内容是 `schema: 1` 和字符串序列 `environment`，可无损保存空值、首尾空格、Unicode、换行和多个等号。文件和目录替换边界执行 `fsync` 并记录事务 journal；Windows 使用 write-through 替换。空配置写为合法的 `[]`，被删除应用遗留的环境文件也会在成功事务中清除。

## Windows 差异

Windows 使用 `\\.\pipe\pm_tiny` 的 byte-stream 模式承载同一 v3 帧格式。接收端按头部中的
`payload_len` 重组。daemon 主线程通过单个 Asio `io_context` 接收连接和控制请求、处理根进程退出通知并读取日志。
每轮最多处理固定数量的回调，再检查进程状态。各后台日志队列各使用一个线程。

控制管道的 SDDL 在每个 `CreateNamedPipeW` 实例上显式应用，默认允许 `SYSTEM`、管理员和本机交互用户，
并通过 `PIPE_REJECT_REMOTE_CLIENTS` 拒绝远程访问。非法 SDDL 会阻止 daemon 启动。
普通响应使用 `i32 status_code + string message`。结构化命令可在通用字段后附加字段。
`stop/delete/restart` 在 generation 对应的完整进程树操作完成后响应。
`log` 与 `start --log` 使用分块的 `STREAM` 帧，积压和恢复行为与 Linux、Android 一致。

daemon、CLI 和 daemon 注入给应用 SDK 的管道名均可由 `PM_TINY_PIPE_NAME` 覆盖。未设置时，
Windows CLI 会通过 `PM_TINY_HOME\pm_tiny.yaml` 读取 `pm_tiny_pipe_name`，最后才使用
`\\.\pipe\pm_tiny`。该变量可用于并行实例和自动化测试隔离，三端必须使用相同值。完整优先级见
[daemon_configuration.md](daemon_configuration.md)。

Windows CTest 会运行真实 daemon、CLI 和 SDK，覆盖协议表中定义的全部消息类型，并验证半包/粘包解码、非法 magic/version/flags、超长 payload、慢客户端超时、日志分片、依赖顺序和心跳策略。详见 [windows_port_status.md](windows_port_status.md)。

进程状态整数新增值 `9`，文本表示为 `blocked`，表示程序尚未启动且被失败依赖阻塞。现有 list
字段位置和二进制布局不变，旧客户端会将未知状态按其既有 fallback 显示。

## 排障

Linux/Android 客户端收到成功的 `quit` 响应后，会等待 daemon PID 退出。`/proc/<pid>/stat` 中的
zombie/退出态视为已经退出，避免父进程尚未 `waitpid` 时无限等待；等待超过 30 秒或被 Ctrl+C
中断时，客户端返回非零并提示检查 daemon 状态和日志。该等待属于 CLI 行为，不改变协议响应布局。

```bash
ss -xl | rg pm_tiny
strace -xx -e trace=connect,read,write -f ./build/pm ls
```

检查客户端和 daemon 使用的 socket 配置是否一致，并确认旧版客户端没有继续连接 v3 daemon。
