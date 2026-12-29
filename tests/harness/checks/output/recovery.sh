#!/usr/bin/env bash
# harness: outputs=2
# A stalled output recovers without disturbing its peers. A second stall on the same output escalates to rebuilding
# the shared renderer and allocator while preserving the session lock.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

log_mark() { wc -l < "$UMBRIEL_LOG"; }

wait_for_log_since() {
  local mark=$1 pattern=$2
  for _ in $(seq 100); do
    if tail -n +"$((mark + 1))" "$UMBRIEL_LOG" | grep -q "$pattern"; then
      return 0
    fi
    sleep 0.05
  done
  echo "timed out waiting for log: $pattern"
  tail -20 "$UMBRIEL_LOG" | sed 's/^/  | /'
  return 1
}

outputs_enabled() {
  "$UMBRIEL" outputs --json | jq -e '
    [.[] | select(.name == "HEADLESS-1" or .name == "HEADLESS-2") | .enabled and .powered]
    | length == 2 and all
  ' > /dev/null
}

# The first sustained stall cycles only the failing output and does not rebuild the shared renderer.
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-1 64 > /dev/null
wait_for_log_since "$mark" "output 'HEADLESS-1': cycling the stalled output"
wait_for_log_since "$mark" "output 'HEADLESS-1': applied mode="
outputs_enabled
if tail -n +"$((mark + 1))" "$UMBRIEL_LOG" | grep -q "recreating renderer and allocator"; then
  echo "a single recoverable output stall unnecessarily recreated the shared renderer"
  exit 1
fi

# Lock the two outputs, then force the output cycle to fail a second time. Recovery must escalate to renderer and
# allocator recreation without dropping the session lock or either output.
lock_log="$UMBRIEL_RUNTIME_DIR/lock.log"
lock_fifo="$UMBRIEL_RUNTIME_DIR/lock-control"
mkfifo "$lock_fifo"
exec {lock_fd}<> "$lock_fifo"
"$UMBRIEL_LOCK_CLIENT" <&"$lock_fd" > "$lock_log" 2>&1 &
lock_pid=$!
await_lines "$lock_log" 'locked$' 1
"$UMBRIEL" lock --json | jq -e '.state == "locked"' > /dev/null

mark=$(log_mark)
"$UMBRIEL" msg dpms-off HEADLESS-2 > /dev/null
"$UMBRIEL" output-frame-fail HEADLESS-2 1 > /dev/null
"$UMBRIEL" msg dpms-on HEADLESS-2 > /dev/null 2>&1 || true
wait_for_log_since "$mark" "output 'HEADLESS-2': failed to restore power; scheduling output recovery"
wait_for_log_since "$mark" "output 'HEADLESS-2': cycling the stalled output"
wait_for_log_since "$mark" "output 'HEADLESS-2': applied mode="
outputs_enabled

# A second stall while the output is locked and the first recovery stage is still active escalates to rebuilding the
# shared renderer and allocator.
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-2 64 > /dev/null
wait_for_log_since "$mark" "cycling was not sufficient; recreating renderer and allocator"
wait_for_log_since "$mark" "recreated renderer and restored 2 output(s)"
"$UMBRIEL" settle > /dev/null

kill -0 "$lock_pid"
"$UMBRIEL" lock --json | jq -e '. == {id:1, state:"locked", logind:"none"}' > /dev/null
outputs_enabled

echo "output stalls recover in place, escalate to renderer recreation only when needed, and preserve the lock"
