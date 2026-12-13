#!/usr/bin/env bash
# harness: xwayland=true
# harness: outputs=2
# An independent X11 top-level follows its focused peer only when the opening rule opts in.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly parent=xwayland-dialog-parent child=xwayland-dialog-child
baseline=$(cat "$UMBRIEL_CONFIG")
readonly baseline
phase=initial

configure() {
  local capture=$1
  shift
  {
    printf '%s\n' "$baseline"
    cat <<CONFIG
[animation]
enabled = false
[input.focus]
follows_mouse = "off"
[output.HEADLESS-1]
position = [0, 0]
workspaces = 2
[output.HEADLESS-2]
position = [1280, 0]
[[scratchpad]]
name = "tool"
layout.mode = "dwindle"
capture_launches = $capture
[[scratchpad]]
name = "other"
[[window_rule]]
match.app_id = "^UmbrielXwaylandDialog$"
match.title = "^(xwayland-dialog-child|other-process)$"
default_floating = true
CONFIG
    printf '%s\n' "$@"
  } > "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}

expect_window() {
  local title=$1 condition=$2
  window_by_title "$title" | jq -e --arg home "$home" --arg second "$second" --argjson source "$source_pid" \
    "$condition" > /dev/null || {
    echo "$phase: expected $title to satisfy $condition: $("$UMBRIEL" windows --json)"
    exit 1
  }
}

map_independent() {
  expect_window "$parent" "$1"
  printf 'map-dialog\n' >&8
  await_window "$child"
  "$UMBRIEL" settle > /dev/null
  expect_window "$child" '.xwayland and .parent == "" and .pid == $source and .floating'
}

unmap_independent() {
  printf 'unmap-dialog\n' >&8
  await_window_closed "$child"
  "$UMBRIEL" settle > /dev/null
}

show_tool() {
  "$UMBRIEL" msg scratchpad-toggle tool > /dev/null
  "$UMBRIEL" settle > /dev/null
}

readonly focused='.active and .visible and .scratchpad == "tool"'
readonly hidden='(.visible | not) and .scratchpad == "tool"'
readonly workspace='.visible and .scratchpad == "" and .workspace == $home'
readonly enabled='inherit_scratchpad = true'
readonly background='default_focused = false'

configure true
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 400 300
"$UMBRIEL" settle > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/dialog"
exec 8<> "$UMBRIEL_RUNTIME_DIR/dialog"
"$UMBRIEL_XWAYLAND_DIALOG_CLIENT" --independent <&8 > "$UMBRIEL_RUNTIME_DIR/dialog.log" 2>&1 &
await_window "$parent"
home=$(window_by_title "$parent" | jq -er '.workspace | select(length > 0)')
second=$("$UMBRIEL" workspaces --json | jq -er '.[] | select(.output == "HEADLESS-1" and .index == 2) | .id')
source_pid=$(window_by_title "$parent" | jq -er '.pid | select(. > 0)')
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null

phase="off by default"
show_tool
map_independent "$focused"
expect_window "$child" "$workspace"
unmap_independent

phase="full scratchpad"
configure true "$enabled"
show_tool
map_independent "$focused"
expect_window "$child" '.scratchpad == "tool" and .visible'
expect_window "$parent" '.visible'
unmap_independent

phase="single-window scratchpad"
"$UMBRIEL" msg scratchpad-window-show-next tool > /dev/null
"$UMBRIEL" settle > /dev/null
map_independent "$focused"
expect_window "$child" "$focused"
expect_window "$parent" "$hidden"
"$UMBRIEL" msg scratchpad-window-show-next tool > /dev/null
"$UMBRIEL" settle > /dev/null
expect_window "$parent" "$focused"
expect_window "$child" "$hidden"
unmap_independent

phase="background window in single-window mode"
configure true "$enabled" "$background"
map_independent "$focused"
expect_window "$parent" "$focused"
expect_window "$child" "$hidden"
unmap_independent

phase="hidden scratchpad"
show_tool
map_independent "$hidden"
expect_window "$child" "$workspace"
expect_window "$parent" "$hidden"
unmap_independent
show_tool

# Keep the source focused across cases. Prove that the same background rule normally inherits.
check_placement() {
  phase=$1
  configure "$2" "$background" "$enabled" "$3"
  map_independent "$focused"
  expect_window "$child" "$4"
  expect_window "$parent" "$focused"
  unmap_independent
}
check_placement control true '' '.scratchpad == "tool" and .visible'
check_placement disabled true $'[[window_rule]]\nmatch.title = "^xwayland-dialog-child$"\ninherit_scratchpad = false' "$workspace"
check_placement output true 'default_output = "HEADLESS-1"' "$workspace"
check_placement workspace true 'default_workspace = 2' '.scratchpad == "" and .workspace == $second'
check_placement scratchpad true 'default_scratchpad = "other"' '.scratchpad == "other" and (.visible | not)'
check_placement pinned true 'default_pinned = true' '.scratchpad == "" and .pinned'
check_placement capture_launches false '' "$workspace"
check_placement reenabled true '' '.scratchpad == "tool" and .visible'

phase="same class, different process"
expect_window "$parent" "$focused"
mkfifo "$UMBRIEL_RUNTIME_DIR/peer"
exec 9<> "$UMBRIEL_RUNTIME_DIR/peer"
APP_ID=UmbrielXwaylandDialog "$UMBRIEL_XWAYLAND_FOCUS_CLIENT" other-process <&9 > "$UMBRIEL_RUNTIME_DIR/peer.log" 2>&1 &
await_window other-process
"$UMBRIEL" settle > /dev/null
expect_window other-process '.xwayland and .app_id == "UmbrielXwaylandDialog" and .pid > 0 and .pid != $source and .floating'
expect_window other-process "$workspace"
expect_window "$parent" "$focused"

phase="source restored to workspace"
"$UMBRIEL" msg window-restore-from-scratchpad tool > /dev/null
"$UMBRIEL" settle > /dev/null
map_independent "$workspace and .active"
expect_window "$child" "$workspace"
unmap_independent

# With follows_mouse off, keyboard focus stays in the left pad while the pointer moves right.
phase="keyboard focus and pointer on different outputs"
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
show_tool
readonly left_pad='.active and .visible and .scratchpad == "tool" and .output == "HEADLESS-1"'
point_right() {
  "$UMBRIEL_POINTER_CLIENT" 2560 720 move 1920 360
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL" workspaces --json | jq -e 'any(.[]; .output == "HEADLESS-2" and .focused)' > /dev/null || {
    echo "$phase: expected the pointer on HEADLESS-2"
    exit 1
  }
}

# Without inheritance the window opens on the pointer output. An explicit output must still win.
for mode in ordinary explicit; do
  phase="cross-output $mode placement"
  if [[ $mode == ordinary ]]; then
    configure true "$background"
  else
    configure true "$enabled" "$background" 'default_output = "HEADLESS-2"'
  fi
  point_right
  map_independent "$left_pad"
  expect_window "$child" '.output == "HEADLESS-2" and .scratchpad == "" and .visible'
  unmap_independent
done

phase="cross-output inheritance"
configure true "$enabled"
point_right
map_independent "$left_pad"
expect_window "$child" "$left_pad"
expect_window "$child" '.x >= 0 and .x + .w <= 1280'
expect_window "$parent" '.scratchpad == "tool" and .output == "HEADLESS-1" and .visible'

phase="cross-output restore"
"$UMBRIEL" msg window-restore-from-scratchpad tool > /dev/null
"$UMBRIEL" settle > /dev/null
expect_window "$child" '.output == "HEADLESS-1" and .workspace == $home and .scratchpad == "" and .floating'
echo "Xwayland inheritance, single-window focus, overrides, exclusions and cross-output placement verified"
