#!/usr/bin/env bash
# A layer-shell launcher passes a trusted activation token to a client that maps without redeeming it.
set -euo pipefail

readonly layer_log="$UMBRIEL_RUNTIME_DIR/launcher-layer.log"

"$UMBRIEL" msg scratchpad-toggle default > /dev/null
LAYER_ACTIVATION_TOKEN=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 20 keyboard=exclusive > "$layer_log" 2>&1 &
for _ in $(seq 50); do
  grep -q '^keyboard-enter$' "$layer_log" && break
  sleep 0.1
done
grep -q '^keyboard-enter$' "$layer_log"

request_token() {
  local previous=${token:-}
  "$UMBRIEL_POINTER_CLIENT" 1280 720 tap 30 pause 5000 > "$UMBRIEL_RUNTIME_DIR/launcher-key-$1.log" 2>&1 &
  for _ in $(seq 50); do
    token=$(sed -n 's/^activation-token //p' "$layer_log" | tail -n 1)
    [[ -n $token && $token != "$previous" ]] && return 0
    sleep 0.1
  done
  echo "launcher did not receive a new activation token"
  return 1
}

wait_pad() {
  local title=$1 expected=$2 windows actual=
  for _ in $(seq 50); do
    windows=$("$UMBRIEL" windows --json)
    actual=$(jq -r --arg title "$title" '.[] | select(.title == $title) | (if .scratchpad == "" then "<none>" else .scratchpad end)' <<< "$windows")
    [[ $actual == "$expected" ]] && return 0
    sleep 0.1
  done
  echo "expected $title scratchpad=$expected, got $actual"
  return 1
}

request_token inherited
env -u UMBRIEL_LAUNCH_TOKEN -u ACTIVATE_ON_START XDG_ACTIVATION_TOKEN="$token" LOG_CONFIGURES=1 \
  "$UMBRIEL_UNMAP_CLIENT" launcher-arrival 300 200 > "$UMBRIEL_RUNTIME_DIR/launcher-arrival.log" 2>&1 &
wait_pad launcher-arrival default
opening_size=$(grep -m 1 '^configured-size=' "$UMBRIEL_RUNTIME_DIR/launcher-arrival.log")
if [[ $opening_size != configured-size=0x0 ]]; then
  echo "expected launcher-arrival to choose its own opening size in the pad, got $opening_size"
  exit 1
fi

inherited_token=$token

# Explicit activation can still choose the target while an earlier toplevel is waiting to map.
request_token explicit
readonly pending_log="$UMBRIEL_RUNTIME_DIR/launcher-pending.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/launcher-pending-fifo"
exec {pending_fd}<>"$UMBRIEL_RUNTIME_DIR/launcher-pending-fifo"
env -u UMBRIEL_LAUNCH_TOKEN -u ACTIVATE_ON_START XDG_ACTIVATION_TOKEN="$token" MAP_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" launcher-pending 300 200 <&"$pending_fd" > "$pending_log" 2>&1 &
for _ in $(seq 50); do
  grep -q '^map-pending$' "$pending_log" && break
  sleep 0.1
done
grep -q '^map-pending$' "$pending_log"

env -u UMBRIEL_LAUNCH_TOKEN XDG_ACTIVATION_TOKEN="$token" ACTIVATE_ON_START=1 \
  "$UMBRIEL_UNMAP_CLIENT" launcher-explicit 300 200 > "$UMBRIEL_RUNTIME_DIR/launcher-explicit.log" 2>&1 &
wait_pad launcher-explicit default
printf m >&"$pending_fd"
wait_pad launcher-pending '<none>'

env -u UMBRIEL_LAUNCH_TOKEN -u ACTIVATE_ON_START XDG_ACTIVATION_TOKEN="$inherited_token" \
  "$UMBRIEL_UNMAP_CLIENT" launcher-second 300 200 > "$UMBRIEL_RUNTIME_DIR/launcher-second.log" 2>&1 &
wait_pad launcher-second '<none>'
