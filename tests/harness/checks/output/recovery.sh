#!/usr/bin/env bash
# harness: outputs=2
# Stalled outputs recover in place, failed restores remain retryable, and renderer escalation preserves the lock.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

log_mark() { wc -l < "$UMBRIEL_LOG"; }

wait_for_log_since() {
  local mark=$1 pattern=$2 expected=${3:-1} count=0
  for _ in $(seq 1 200); do
    count=$(tail -n +"$((mark + 1))" "$UMBRIEL_LOG" | grep -c "$pattern" || true)
    ((count >= expected)) && return 0
    sleep 0.05
  done
  echo "timed out waiting for $expected '$pattern' in $UMBRIEL_LOG"
  tail -20 "$UMBRIEL_LOG" | sed 's/^/  | /'
  return 1
}

outputs_enabled() {
  "$UMBRIEL" outputs --json | jq -e '
    [.[] | select(.name == "HEADLESS-1" or .name == "HEADLESS-2") | .enabled and .powered]
    | length == 2 and all
  ' > /dev/null
}

wait_for_outputs_enabled() {
  for _ in $(seq 1 200); do
    if outputs_enabled; then
      return 0
    fi
    sleep 0.05
  done
  echo "outputs did not recover: $("$UMBRIEL" outputs --json)"
  return 1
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

# Lock both outputs, then force a failed DPMS wake. The slow retry should bring the output back with the lock intact.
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
"$UMBRIEL" output-commit-fail HEADLESS-2 1 > /dev/null
"$UMBRIEL" msg dpms-on HEADLESS-2 > /dev/null 2>&1 || true
wait_for_log_since "$mark" "output 'HEADLESS-2': failed to restore output"
wait_for_log_since "$mark" "output 'HEADLESS-2': retrying failed output restore"
wait_for_log_since "$mark" "output 'HEADLESS-2': applied mode="
outputs_enabled

# Escalate to shared renderer recovery while both output restores fail once. An explicit dpms-on must remain able to
# recover physically disabled outputs instead of being treated as an already-satisfied power request.
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-2 64 > /dev/null
wait_for_log_since "$mark" "output 'HEADLESS-2': cycling the stalled output"
wait_for_log_since "$mark" "output 'HEADLESS-2': applied mode="

mark=$(log_mark)
"$UMBRIEL" output-commit-fail HEADLESS-1 1 > /dev/null
"$UMBRIEL" output-commit-fail HEADLESS-2 1 > /dev/null
"$UMBRIEL" output-frame-fail HEADLESS-2 64 > /dev/null
wait_for_log_since "$mark" "cycling was not sufficient; recreating renderer and allocator"
wait_for_log_since "$mark" "failed to restore output" 2
mark=$(log_mark)
"$UMBRIEL" msg dpms-on > /dev/null
wait_for_log_since "$mark" "output 'HEADLESS-1': applied mode="
wait_for_log_since "$mark" "output 'HEADLESS-2': applied mode="
wait_for_outputs_enabled

# Establish one healthy output cycle, then fail both restores during renderer escalation. HEADLESS-2 also fails its
# first automatic retry, leaving it to recover on a later retry without any input or DPMS action.
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-1 64 > /dev/null
wait_for_log_since "$mark" "output 'HEADLESS-1': cycling the stalled output"
wait_for_log_since "$mark" "output 'HEADLESS-1': applied mode="

"$UMBRIEL" output-commit-fail HEADLESS-1 1 > /dev/null
"$UMBRIEL" output-commit-fail HEADLESS-2 2 > /dev/null
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-1 64 > /dev/null
wait_for_log_since "$mark" "cycling was not sufficient; recreating renderer and allocator"
wait_for_log_since "$mark" "failed to restore output" 2
wait_for_log_since "$mark" "retrying failed output restore" 3
wait_for_log_since "$mark" "output 'HEADLESS-1': applied mode="
wait_for_log_since "$mark" "output 'HEADLESS-2': applied mode="
wait_for_outputs_enabled

# The renderer stage is still active. Keep failing frames beyond the threshold; after the stabilization window the
# policy must start over with a retry instead of dropping the stall permanently.
mark=$(log_mark)
"$UMBRIEL" output-frame-fail HEADLESS-1 1000 > /dev/null
wait_for_log_since "$mark" "output 'HEADLESS-1': cycling the stalled output"
wait_for_log_since "$mark" "output 'HEADLESS-1': applied mode="
wait_for_outputs_enabled
if tail -n +"$((mark + 1))" "$UMBRIEL_LOG" | grep -q "recreating renderer and allocator"; then
  echo "a repeated stall after renderer recovery escalated instead of retrying from the first tier"
  exit 1
fi

kill -0 "$lock_pid"
"$UMBRIEL" lock --json | jq -e '. == {id:1, state:"locked", logind:"none"}' > /dev/null

echo "stalled outputs retry in place, failed restores recover on input or slow retry, and renderer escalation preserves the lock"
