#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 || $# -gt 3 ]]; then
    echo "usage: $0 <adb-serial> [android-install-dir] [memory-fixture]" >&2
    exit 2
fi

SERIAL=$1
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
EXPECTED_VERSION=$(tr -d '\r\n' < "$ROOT/VERSION")
source "$ROOT/scripts/android_production_guard.sh"
INSTALL_DIR=${2:-"$ROOT/build-release-android-arm64-v8a/release-bin"}
if [[ -x "$INSTALL_DIR/bin/pm_tiny" && -x "$INSTALL_DIR/bin/pm2" ]]; then
    DAEMON_BIN="$INSTALL_DIR/bin/pm_tiny"
    CLIENT_BIN="$INSTALL_DIR/bin/pm2"
    DEFAULT_FIXTURE="$INSTALL_DIR/bin/memory_growth_fixture"
else
    DAEMON_BIN="$INSTALL_DIR/pm_tiny"
    CLIENT_BIN="$INSTALL_DIR/pm2"
    DEFAULT_FIXTURE="$INSTALL_DIR/memory_growth_fixture"
fi
FIXTURE=${3:-"$DEFAULT_FIXTURE"}
for file in "$DAEMON_BIN" "$CLIENT_BIN" "$FIXTURE"; do
    [[ -x "$file" ]] || { echo "missing required executable: $file" >&2; exit 1; }
done

ADB=(adb -s "$SERIAL")
"${ADB[@]}" get-state | tr -d '\r' | grep -qx device
REMOTE="/data/local/tmp/pm_tiny_memory_${SERIAL}_$$"
SOCKET="$REMOTE/pm.sock"
ARTIFACT_DIR="$ROOT/build/test-artifacts/android/$(date +%Y%m%d-%H%M%S)-${SERIAL}-memory"
mkdir -p "$ARTIFACT_DIR"
PRODUCTION_PID=$("${ADB[@]}" shell pidof pm_tiny | tr -d '\r')
[[ "$PRODUCTION_PID" =~ ^[0-9]+$ ]]
capture_production_state "$ARTIFACT_DIR/production-before.json"
FINAL_STATUS=FAIL

cleanup() {
    local exit_code=$?
    set +e
    "${ADB[@]}" shell "env PM_TINY_HOME='$REMOTE/home' PM_TINY_SOCK_FILE='$SOCKET' PM_TINY_UDS_ABSTRACT_NAMESPACE=0 '$REMOTE/pm2_test' quit >/dev/null 2>&1 || true"
    capture_production_state "$ARTIFACT_DIR/production-after.json"
    assert_production_unchanged "$ARTIFACT_DIR/production-before.json" \
        "$ARTIFACT_DIR/production-after.json" || exit_code=1
    "${ADB[@]}" shell "rm -rf '$REMOTE'" >/dev/null 2>&1 || true
    printf 'status=%s\nexit_code=%d\n' "$FINAL_STATUS" "$exit_code" > "$ARTIFACT_DIR/result.txt"
    exit "$exit_code"
}
trap cleanup EXIT

"${ADB[@]}" shell "mkdir -p '$REMOTE/home/logs' '$REMOTE/home/environ'"
"${ADB[@]}" push "$DAEMON_BIN" "$REMOTE/pm_tiny_test" >/dev/null
"${ADB[@]}" push "$CLIENT_BIN" "$REMOTE/pm2_test" >/dev/null
"${ADB[@]}" push "$FIXTURE" "$REMOTE/memory_growth_fixture" >/dev/null
"${ADB[@]}" shell "chmod 755 '$REMOTE/pm_tiny_test' '$REMOTE/pm2_test' '$REMOTE/memory_growth_fixture'"
cat > "$ARTIFACT_DIR/prog.yaml" <<EOF
- name: memory_probe
  cwd: $REMOTE
  executable: $REMOTE/memory_growth_fixture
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
"${ADB[@]}" push "$ARTIFACT_DIR/prog.yaml" "$REMOTE/prog.yaml" >/dev/null
"${ADB[@]}" shell "env PM_TINY_HOME='$REMOTE/home' PM_TINY_SOCK_FILE='$SOCKET' PM_TINY_UDS_ABSTRACT_NAMESPACE=0 PM_TINY_PROG_CFG_FILE='$REMOTE/prog.yaml' nohup '$REMOTE/pm_tiny_test' >'$REMOTE/daemon.log' 2>&1 &"

remote_pm() {
    "${ADB[@]}" shell "env PM_TINY_HOME='$REMOTE/home' PM_TINY_SOCK_FILE='$SOCKET' PM_TINY_UDS_ABSTRACT_NAMESPACE=0 '$REMOTE/pm2_test' $*" | tr -d '\r'
}
for _ in $(seq 1 120); do
    if remote_pm version 2>/dev/null | grep -q "$EXPECTED_VERSION"; then break; fi
    sleep .1
done
remote_pm version | grep -q "$EXPECTED_VERSION"

remote_pm inspect memory_probe > "$ARTIFACT_DIR/inspect.txt"
python3 - "$ARTIFACT_DIR/inspect.txt" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
for key, value in {"memory_limit_kb": 131072, "memory_threshold_kb": 4096,
                   "memory_threshold_samples": 2, "memory_check_interval_s": 1}.items():
    assert re.search(r"\|\s*" + key + r"\s*\|\s*" + str(value) + r"\s*\|", text), text
PY

for _ in $(seq 1 160); do
    status=$(remote_pm list --json 2>/dev/null || true)
    if python3 -c 'import json,sys; p=next(x for x in json.load(sys.stdin)["processes"] if x["name"]=="memory_probe"); raise SystemExit(0 if p["generation"] >= 2 else 1)' <<<"$status"; then break; fi
    sleep .1
done
printf '%s\n' "$status" > "$ARTIFACT_DIR/list.json"
python3 -c 'import json,sys; p=next(x for x in json.load(sys.stdin)["processes"] if x["name"]=="memory_probe"); assert p["generation"]>=2 and p["peak_memory_kib"]>4096' <<<"$status"
events=$(remote_pm events memory_probe --limit 50 --json)
printf '%s\n' "$events" > "$ARTIFACT_DIR/events.json"
python3 -c 'import json,sys; e=json.load(sys.stdin)["events"]; assert any(x["event"]=="memory_breach" and x.get("value_kib",0)>4096 for x in e); assert any(x["event"]=="restart_scheduled" for x in e)' <<<"$events"
remote_pm stop memory_probe >/dev/null
remote_pm delete memory_probe >/dev/null
remote_pm events memory_probe --limit 50 --json > "$ARTIFACT_DIR/events-after-delete.json"
python3 - "$ARTIFACT_DIR/events-after-delete.json" <<'PY'
import json, sys
events = json.load(open(sys.argv[1], encoding="utf-8"))["events"]
assert sum(event["event"] == "delete" for event in events) == 1, events
PY
FINAL_STATUS=PASS
echo "android memory monitor: PASS"
