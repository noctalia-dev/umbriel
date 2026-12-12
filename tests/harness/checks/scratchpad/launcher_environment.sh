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
env -u UMBRIEL_LAUNCH_TOKEN -u ACTIVATE_ON_START XDG_ACTIVATION_TOKEN="$token" \
  "$UMBRIEL_UNMAP_CLIENT" launcher-arrival 300 200 > "$UMBRIEL_RUNTIME_DIR/launcher-arrival.log" 2>&1 &
wait_pad launcher-arrival default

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

show_default() {
  if ! "$UMBRIEL" windows --json | jq -e 'any(.[]; .scratchpad == "default" and .visible)' > /dev/null; then
    "$UMBRIEL" msg scratchpad-toggle default > /dev/null
  fi
}

# Exercise each path independently, so a failure in one does not hide the others.
status=0
for transition in explicit replace expired; do
  show_default
  request_token "$transition-successor"
  log="$UMBRIEL_RUNTIME_DIR/$transition-successor.log"
  launch=(env -u ACTIVATE_ON_START "XDG_ACTIVATION_TOKEN=$token")
  if [[ $transition == explicit ]]; then
    launch+=(STARTUP_TRANSITION=explicit)
  else
    launch+=(ACTIVATE_ON_START=1 STARTUP_TRANSITION=replace)
  fi
  "${launch[@]}" "$UMBRIEL_UNMAP_CLIENT" "startup-$transition" 300 200 <&"$pending_fd" > "$log" 2>&1 &
  startup_pid=$!
  wait_pad "startup-$transition" default
  if [[ $transition == replace ]]; then
    "$UMBRIEL" msg scratchpad-toggle default > /dev/null
  fi
  expected=default
  if [[ $transition == expired ]]; then
    printf s >&"$pending_fd"
    for _ in $(seq 50); do
      grep -q '^startup-destroyed$' "$log" && break
      sleep 0.1
    done
    grep -q '^startup-destroyed$' "$log"
    sleep 2.1 # real time: expire the implicit replacement window after the destroy roundtrip
    expected='<none>'
  fi
  printf m >&"$pending_fd"
  if wait_pad startup-main "$expected"; then
    if [[ $transition == replace ]]; then
      "$UMBRIEL" windows --json | jq -e 'any(.[]; .title == "startup-main" and (.visible | not) and (.active | not))' \
        > /dev/null || status=1
    fi
  else
    status=1
  fi
  kill "$startup_pid"
  wait "$startup_pid" 2>/dev/null || true
done

show_default
request_token cross-client
XDG_ACTIVATION_TOKEN="$token" "$UMBRIEL_UNMAP_CLIENT" launcher-first 300 200 \
  > "$UMBRIEL_RUNTIME_DIR/launcher-first.log" 2>&1 &
wait_pad launcher-first default
XDG_ACTIVATION_TOKEN="$token" ACTIVATE_ON_START=1 "$UMBRIEL_UNMAP_CLIENT" launcher-cross-client 300 200 \
  > "$UMBRIEL_RUNTIME_DIR/launcher-cross-client.log" 2>&1 &
wait_pad launcher-cross-client '<none>' || status=1

show_default
"$UMBRIEL" msg spawn "exec env -u UMBRIEL_LAUNCH_TOKEN -u XDG_ACTIVATION_TOKEN -u DESKTOP_STARTUP_ID \
  '$UMBRIEL_UNMAP_CLIENT' launcher-spawn 300 200" > /dev/null
wait_pad launcher-spawn default || status=1
exit "$status"
