#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
BIN=${PM_TINY_TEST_BIN:-"$ROOT/build"}
TEST_ROOT=$(mktemp -d /tmp/pm_tiny_cwd_persistence.XXXXXX)
DAEMON_PID=0

cleanup() {
    set +e
    if (( DAEMON_PID > 0 )) && kill -0 "$DAEMON_PID" 2>/dev/null; then
        PM_TINY_HOME="$TEST_ROOT/home" PM_TINY_SOCK_FILE="$TEST_ROOT/pm.sock" \
            "$BIN/pm" quit >/dev/null 2>&1 || kill "$DAEMON_PID" 2>/dev/null
        wait "$DAEMON_PID" 2>/dev/null
    fi
    rm -rf "$TEST_ROOT"
}
trap cleanup EXIT

mkdir -p "$TEST_ROOT/home" "$TEST_ROOT/logs" "$TEST_ROOT/environ" "$TEST_ROOT/stale-cwd"
printf '%s\n' '[]' > "$TEST_ROOT/prog.yaml"
cat > "$TEST_ROOT/pm_tiny.yaml" <<EOF
pm_tiny_home_dir: $TEST_ROOT/home
pm_tiny_sock_file: $TEST_ROOT/pm.sock
pm_tiny_log_file: $TEST_ROOT/pm.log
pm_tiny_prog_cfg_file: $TEST_ROOT/prog.yaml
pm_tiny_app_log_dir: $TEST_ROOT/logs
pm_tiny_app_environ_dir: $TEST_ROOT/environ
pm_tiny_uds_abstract_namespace: false
EOF

export PM_TINY_HOME="$TEST_ROOT/home"
export PM_TINY_SOCK_FILE="$TEST_ROOT/pm.sock"
export PM_TINY_PROG_CFG_FILE="$TEST_ROOT/prog.yaml"
export PM_TINY_LOG_FILE="$TEST_ROOT/pm.log"
export PM_TINY_APP_LOG_DIR="$TEST_ROOT/logs"
export PM_TINY_APP_ENVIRON_DIR="$TEST_ROOT/environ"

"$BIN/pm_tiny" -c "$TEST_ROOT/pm_tiny.yaml" >"$TEST_ROOT/daemon.out" 2>&1 &
DAEMON_PID=$!
for _ in $(seq 1 100); do
    [[ -S "$TEST_ROOT/pm.sock" ]] && break
    sleep .02
done
[[ -S "$TEST_ROOT/pm.sock" ]]

"$BIN/pm" start stale_cwd --cwd "$TEST_ROOT/stale-cwd" --no-daemon -- /usr/bin/sleep 30 >/dev/null
"$BIN/pm" save >/dev/null
cp "$TEST_ROOT/prog.yaml" "$TEST_ROOT/prog.before"
rmdir "$TEST_ROOT/stale-cwd"

"$BIN/pm" list --json | python3 -c '
import json, sys
item = next(item for item in json.load(sys.stdin)["processes"] if item["name"] == "stale_cwd")
assert item["state"] in ("starting", "online")
'

set +e
"$BIN/pm" save >"$TEST_ROOT/save.out" 2>&1
SAVE_STATUS=$?
set -e
[[ $SAVE_STATUS -ne 0 ]]
grep -q 'Program `stale_cwd` working directory does not exist' "$TEST_ROOT/save.out"
grep -qF "$TEST_ROOT/stale-cwd" "$TEST_ROOT/save.out"
cmp "$TEST_ROOT/prog.before" "$TEST_ROOT/prog.yaml"
[[ ! -e "$TEST_ROOT/prog.yaml.save-journal" ]]

"$BIN/pm" stop stale_cwd --no-list >/dev/null
set +e
"$BIN/pm" start stale_cwd >"$TEST_ROOT/start.out" 2>&1
START_STATUS=$?
set -e
[[ $START_STATUS -ne 0 ]]
grep -q 'start failed for `stale_cwd`: working directory does not exist' "$TEST_ROOT/start.out"
grep -qF "$TEST_ROOT/stale-cwd" "$TEST_ROOT/start.out"
"$BIN/pm" list --json | python3 -c '
import json, sys
item = next(item for item in json.load(sys.stdin)["processes"] if item["name"] == "stale_cwd")
assert item["state"] == "failed"
'

"$BIN/pm" delete stale_cwd --no-list >/dev/null
"$BIN/pm" save >/dev/null
"$BIN/pm" quit >/dev/null
wait "$DAEMON_PID"
DAEMON_PID=0
echo "cwd persistence integration: PASS"
