#!/usr/bin/env bash
# A data-device drag owns wlroots' pointer and keyboard grabs. An accepted drop must focus the target window even with
# follows_mouse disabled, and replay that view into the default keyboard grab before the next key is delivered. The
# target accepts the offer, so this covers the compositor's drop policy rather than a hover-only retarget.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly LEFT_BUTTON=272
readonly DRAG_CLIENT="${UMBRIEL_DRAG_CLIENT:-./build-debug/tests/drag-client}"
readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly SOURCE_LOG="$UMBRIEL_RUNTIME_DIR/data-drag-hover-source.log"
readonly TARGET_LOG="$UMBRIEL_RUNTIME_DIR/data-drag-hover-target.log"

spawn_client() {
  "$CLIENT" "$1" 624 700 > "$2" 2>&1 &
}

wait_for_count() {
  local want=$1
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') -eq $want ]] && return 0
    sleep 0.1
  done
  echo "expected $want windows, got: $("$UMBRIEL" windows --json)"
  return 1
}

active_title() {
  "$UMBRIEL" windows --json | jq -r '[.[] | select(.active) | .title] | if length == 1 then .[0] else "none" end'
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
duration_ms = 1
curve = "linear"

[input.focus]
follows_mouse = "off"
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn_client "data-drag-hover-source" "$SOURCE_LOG"
wait_for_count 1
UMBRIEL_DRAG_TARGET_KEEP_ALIVE=1 "$DRAG_CLIENT" target data-drag-hover-target > "$TARGET_LOG" 2>&1 &
wait_for_count 2
"$UMBRIEL" settle > /dev/null

windows=$("$UMBRIEL" windows --json)
source_id=$(jq -r '.[] | select(.title == "data-drag-hover-source") | .id' <<< "$windows")
target_x=$(jq -r '.[] | select(.title == "data-drag-hover-target") | (.x + .w / 2 | round)' <<< "$windows")
target_y=$(jq -r '.[] | select(.title == "data-drag-hover-target") | (.y + .h / 2 | round)' <<< "$windows")

start_drag() {
  local log=$1 enters=$2
  shift 2
  "$DRAG_CLIENT" > "$log" 2>&1 &
  drag_pid=$!
  await_lines "$log" 'ready$' 1
  "$UMBRIEL" settle > /dev/null

  # Establish focus after the virtual keyboard has connected.
  pointer_hold "$OUTPUT_W" "$OUTPUT_H" move 32 32 -- press "$LEFT_BUTTON" mark pressed hold \
    move "$target_x" "$target_y" mark target hold "$@"
  "$UMBRIEL" msg window-focus "$source_id" > /dev/null
  [[ $(active_title) == data-drag-hover-source ]]
  pointer_step pressed
  await_lines "$log" 'drag-started$' 1
  pointer_step target
  await_lines "$TARGET_LOG" 'drag-enter$' "$enters"
}

# Escape must cancel an accepted offer before button-up. The owner keeps focus and sees neither half of Escape.
cancel_log="$UMBRIEL_RUNTIME_DIR/data-drag-cancel.log"
start_drag "$cancel_log" 1 key-press 1 mark escape hold key-release 1 release "$LEFT_BUTTON" tap 48
pointer_step escape
await_lines "$cancel_log" 'drag-cancelled$' 1
await_lines "$TARGET_LOG" 'drag-leave$' 1
pointer_release
wait "$drag_pid"
await_lines "$SOURCE_LOG" 'key 48 1$' 1
if grep -q '^key 1 ' "$SOURCE_LOG" "$TARGET_LOG" || grep -q '^drop-received$' "$TARGET_LOG"; then
  echo "cancellation leaked Escape or dropped onto the target: source=$(< "$SOURCE_LOG") target=$(< "$TARGET_LOG")"
  exit 1
fi

start_drag "$UMBRIEL_RUNTIME_DIR/data-drag-hover.log" 2 release "$LEFT_BUTTON" tap 30
pointer_release
await_lines "$TARGET_LOG" 'drop-received$' 1
wait "$drag_pid"

# The drag grab consumed motion while crossing into the target. Releasing over it must focus the accepted target,
# without follows_mouse, an IPC focus command, or another border crossing.
if [[ $(active_title) != data-drag-hover-target ]]; then
  echo "drag completion did not focus the window under the pointer: $("$UMBRIEL" windows --json)"
  exit 1
fi

await_lines "$TARGET_LOG" 'key 30 1$' 1
if grep -q '^key 30 1$' "$SOURCE_LOG"; then
  echo "drag source received typing after the target became active: source=$(< "$SOURCE_LOG") target=$(< "$TARGET_LOG")"
  exit 1
fi

echo "Escape cancelled the data drag and the next drop focused the target"
