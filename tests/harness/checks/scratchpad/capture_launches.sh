#!/usr/bin/env bash
# A scratchpad with capture_launches = false opens launches made while it is shown on the workspace under it, whether
# it shows every window or one, while its own spawn_when_empty application still joins it.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"

cat >> "$UMBRIEL_CONFIG" <<EOF

[animation]
enabled = false

[[scratchpad]]
name = "tool"
capture_launches = false
spawn_when_empty = "exec '$CLIENT' tool-own 300 200 > '$UMBRIEL_RUNTIME_DIR/tool-own.log' 2>&1"
EOF
"$UMBRIEL" msg config-reload > /dev/null

field() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg key "$2" '.[] | select(.title == $title) | .[$key]'
}

wait_field() {
  local actual=
  for _ in $(seq 80); do
    actual=$(field "$1" "$2")
    [[ $actual == "$3" ]] && return 0
    sleep 0.05
  done
  echo "expected $1 $2=$3, got '$actual': $("$UMBRIEL" windows --json)"
  exit 1
}

# `$1` is the launched window's title; it must open focused and visible on the workspace, with the pad hidden.
launch_to_workspace() {
  "$UMBRIEL" msg spawn "exec '$CLIENT' '$1' 300 200 > '$UMBRIEL_RUNTIME_DIR/$1.log' 2>&1" > /dev/null
  wait_field "$1" active true
  [[ $(field "$1" scratchpad) == "" && $(field "$1" visible) == true ]] || {
    echo "$1 did not open on the workspace: $("$UMBRIEL" windows --json)"
    exit 1
  }
  wait_field tool-own visible false
}

"$UMBRIEL" msg scratchpad-toggle tool > /dev/null
wait_field tool-own active true
wait_field tool-own scratchpad tool

"$CLIENT" tool-second 300 200 > "$UMBRIEL_RUNTIME_DIR/tool-second.log" 2>&1 &
wait_field tool-second active true
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
wait_field tool-second scratchpad tool

"$UMBRIEL" msg scratchpad-toggle tool > /dev/null
wait_field tool-own visible true
launch_to_workspace launched-all

"$UMBRIEL" msg scratchpad-window-cycle tool > /dev/null
"$UMBRIEL" settle
launch_to_workspace launched-one

echo "a non-capturing pad sent launches to the workspace in both show modes and still took its own application"
