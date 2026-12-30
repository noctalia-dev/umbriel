#!/usr/bin/env bash
# harness: outputs=2
# The first configure decides inheritance. Keyboard focus at map decides whether the new member can take focus.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
msg() { "$UMBRIEL" msg "$@" > /dev/null; }
settle() { "$UMBRIEL" settle > /dev/null; }
point() { "$UMBRIEL_POINTER_CLIENT" 2560 720 move "$1" 300; settle; }

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[input.focus]
follows_mouse = "off"
[animation]
enabled = false
[output.HEADLESS-1]
position = [0, 0]
min_workspaces = 1
[output.HEADLESS-2]
position = [1280, 0]
workspaces = 2
[[scratchpad]]
name = "tool"
[[window_rule]]
match.app_id = "^(solo|full|early|moving)$"
match.title = "^independent-peer$"
inherit_scratchpad = true
[[window_rule]]
match.title = "^renamed-peer$"
inherit_scratchpad = true
CONFIG
msg config-reload
settle

expect() {
  window_by_title "$1" | jq -e "$2" > /dev/null || {
    echo "expected $1 to satisfy $2: $("$UMBRIEL" windows --json)"
    exit 1
  }
}

start_peer() {
  local log="$UMBRIEL_RUNTIME_DIR/$1.log"
  mkfifo "$UMBRIEL_RUNTIME_DIR/$1"
  exec 8<> "$UMBRIEL_RUNTIME_DIR/$1"
  HOLD_PEER=1 APP_ID="$1" PEER_APP_ID="$1" "$UMBRIEL_UNMAP_CLIENT" "$1" 480 300 <&8 > "$log" 2>&1 &
  await_window "$1"
  msg window-move-to-scratchpad tool
  msg "${2:-scratchpad-toggle}" tool
  msg window-focus "$(window_by_title "$1" | jq -er .id)"
  settle
  expect "$1" '.active and .scratchpad == "tool" and .output == "HEADLESS-1"'
  printf P >&8
  await_lines "$log" 'peer-held' 1 0.025
}

map_peer() {
  printf C >&8
  await_window independent-peer
  settle
}

close_peer() {
  msg window-close "$(window_by_title independent-peer | jq -er .id)"
  await_window_closed independent-peer
}

# Moving the pointer back over the pad does not restore the keyboard focus cleared on the empty output.
point 400
for mode in solo full; do
  if [[ $mode == solo ]]; then
    start_peer solo scratchpad-window-show-next
    index=2
  else
    start_peer full
    index=1
  fi
  point 1920
  msg workspace-switch --index "$index"
  settle
  point 400
  expect "$mode" '.visible and (.active | not)'
  map_peer
  expect "$mode" '.visible and (.active | not)'
  expect independent-peer '.scratchpad == "tool" and (.active | not)'
  if [[ $mode == solo ]]; then
    expect independent-peer '(.visible | not)'
  else
    expect independent-peer '.visible'
  fi
  close_peer
  msg scratchpad-toggle tool
done

"$UMBRIEL_UNMAP_CLIENT" workspace-window 320 200 > "$UMBRIEL_RUNTIME_DIR/workspace.log" 2>&1 &
await_window workspace-window
start_peer early
msg scratchpad-toggle tool
settle
expect workspace-window '.active'
map_peer
expect independent-peer '.scratchpad == "tool" and (.visible | not) and (.active | not)'
expect workspace-window '.active'
close_peer

# A title that first matches after configure must not trigger a second inheritance decision.
start_peer late
printf TC >&8
await_window renamed-peer
settle
expect renamed-peer '.scratchpad == "" and .workspace != "" and .visible'

# Move the pad while a peer and a token launch are both waiting over an empty middle workspace.
msg workspace-switch --index 2
settle
"$UMBRIEL_UNMAP_CLIENT" neighbor > "$UMBRIEL_RUNTIME_DIR/neighbor.log" 2>&1 &
await_window neighbor
middle=$(window_by_title neighbor | jq -er '.workspace | select(length > 0)')
msg window-move-to-workspace-silent --index 3
settle
start_peer moving
gate="$UMBRIEL_RUNTIME_DIR/token-gate"
log="$UMBRIEL_RUNTIME_DIR/token.log"
mkfifo "$gate"
exec {token_fd}<>"$gate"
msg spawn "exec env MAP_ON_STDIN=1 '$UMBRIEL_UNMAP_CLIENT' token-launch < '$gate' > '$log' 2>&1"
await_lines "$log" 'map-pending$' 1
msg scratchpad-toggle tool
msg workspace-switch --index 1
settle
point 1920
msg scratchpad-toggle tool
settle
expect moving '.active and .output == "HEADLESS-2"'

# Only the token reserves the original workspace. Mapping on the other output must release it immediately.
"$UMBRIEL" workspaces --json | jq -e --arg id "$middle" \
  'any(.[]; .id == $id and .output == "HEADLESS-1" and .active == false and .occupied == false)' > /dev/null || {
  echo "token launch lost its empty workspace before map: $("$UMBRIEL" workspaces --json)"
  exit 1
}
printf m >&"$token_fd"
await_window token-launch
settle
expect token-launch '.scratchpad == "tool" and .output == "HEADLESS-2" and .visible'
expect_pruned() {
  "$UMBRIEL" workspaces --json | jq -e --arg id "$middle" 'all(.[]; .id != $id)' > /dev/null || {
    echo "empty workspace remained after $1 mapped: $("$UMBRIEL" workspaces --json)"
    exit 1
  }
}
expect_pruned token-launch
map_peer
expect independent-peer '.scratchpad == "tool" and .output == "HEADLESS-2" and .visible'
expect_pruned independent-peer
echo "pending peers kept their destination and a token launch released its original workspace on map"
