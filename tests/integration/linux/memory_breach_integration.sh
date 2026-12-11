#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
BIN="${PM_TINY_TEST_BIN:-$ROOT/build}"
TMP="$(mktemp -d /tmp/pm_tiny_memory_breach.XXXXXX)"
DAEMON_PID=0
cleanup() {
    local status=$?
    trap - EXIT
    if [[ "$DAEMON_PID" -gt 0 ]]; then kill "$DAEMON_PID" 2>/dev/null || true; wait "$DAEMON_PID" 2>/dev/null || true; fi
    if [[ $status -ne 0 ]]; then [[ ! -f "$TMP/daemon.out" ]] || tail -200 "$TMP/daemon.out" >&2; fi
    rm -rf "$TMP"
    exit "$status"
}
trap cleanup EXIT
[[ -x "$BIN/pm_tiny" && -x "$BIN/pm" && -x "$BIN/memory_growth_fixture" ]] || { echo "memory breach integration requires pm_tiny, pm, and memory_growth_fixture in $BIN" >&2; exit 2; }
mkdir -p "$TMP/home" "$TMP/logs" "$TMP/environ"
cat > "$TMP/prog.yaml" <<EOF
- name: memory_probe
  cwd: $TMP
  executable: $BIN/memory_growth_fixture
  args: ["16384", "60000"]
  daemon: false
  start_timeout: -1
  heartbeat_timeout: -1
  failure_action: restart
  restart_delay_ms: 0
  restart_max_delay_ms: 0
  restart_window_ms: 10000
  restart_max_attempts: 1
  memory_limit_kb: 131072
  memory_threshold_kb: 4096
  memory_threshold_samples: 2
  memory_check_interval_s: 1
  pty: false
EOF
cat > "$TMP/pm_tiny.yaml" <<EOF
pm_tiny_home_dir: $TMP/home
pm_tiny_sock_file: $TMP/pm.sock
pm_tiny_log_file: $TMP/pm.log
pm_tiny_prog_cfg_file: $TMP/prog.yaml
pm_tiny_app_log_dir: $TMP/logs
pm_tiny_app_environ_dir: $TMP/environ
pm_tiny_uds_abstract_namespace: false
EOF
export PM_TINY_HOME="$TMP/home" PM_TINY_SOCK_FILE="$TMP/pm.sock" PM_TINY_UDS_ABSTRACT_NAMESPACE=false
"$BIN/pm_tiny" -c "$TMP/pm_tiny.yaml" >"$TMP/daemon.out" 2>&1 &
DAEMON_PID=$!
for _ in $(seq 1 100); do [[ -S "$TMP/pm.sock" ]] && break; sleep .05; done
[[ -S "$TMP/pm.sock" ]]
"$BIN/pm" inspect memory_probe > "$TMP/inspect.txt"
python3 - "$TMP/inspect.txt" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
for key, value in {"memory_limit_kb": 131072, "memory_threshold_kb": 4096,
                   "memory_threshold_samples": 2, "memory_check_interval_s": 1}.items():
    assert re.search(r"\|\s*" + key + r"\s*\|\s*" + str(value) + r"\s*\|", text), text
PY
for _ in $(seq 1 160); do
    status=$("$BIN/pm" list --json 2>/dev/null || true)
    if python3 -c 'import json,sys; p=next(x for x in json.load(sys.stdin)["processes"] if x["name"]=="memory_probe"); raise SystemExit(0 if p["generation"]>=2 else 1)' <<<"$status"; then break; fi
    sleep .1
done
python3 -c 'import json,sys; p=next(x for x in json.load(sys.stdin)["processes"] if x["name"]=="memory_probe"); assert p["generation"]>=2 and p["peak_memory_kib"]>4096' <<<"$status"
events=$("$BIN/pm" events memory_probe --limit 50 --json)
python3 -c 'import json,sys; e=json.load(sys.stdin)["events"]; assert any(x["event"]=="memory_breach" and x["name"]=="memory_probe" and x["value_kib"]>4096 for x in e); assert any(x["event"]=="restart_scheduled" for x in e)' <<<"$events"
"$BIN/pm" stop memory_probe >/dev/null
"$BIN/pm" delete memory_probe >/dev/null
events=$("$BIN/pm" events memory_probe --limit 50 --json)
python3 -c 'import json,sys; e=json.load(sys.stdin)["events"]; assert sum(x["event"]=="delete" for x in e)==1, e' <<<"$events"
"$BIN/pm" quit >/dev/null
wait "$DAEMON_PID"
DAEMON_PID=0
