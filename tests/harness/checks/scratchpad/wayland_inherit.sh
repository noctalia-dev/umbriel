#!/usr/bin/env bash
# harness: outputs=2
# Native peers can share a scratchpad without a parent or an activation token.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[input.focus]
follows_mouse = "off"
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[[scratchpad]]
name = "tool"
layout.mode = "dwindle"
[[window_rule]]
match.title = "^native-source$"
inherit_scratchpad = true
[[window_rule]]
match.title = "^independent-(peer|other|fullscreen)$"
inherit_scratchpad = true
default_floating = true
[[window_rule]]
match.title = "^independent-other$"
default_focused = false
[[window_rule]]
match.title = "^independent-peer$"
match.output = "HEADLESS-2"
default_focused = false
default_maximize = true
[[window_rule]]
match.title = "^independent-peer$"
match.output = "HEADLESS-1"
default_floating_size_px = { width = 520, height = 340 }
default_position = { x = 40, y = 40, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

expect_window() {
  local title=$1 condition=$2
  window_by_title "$title" | jq -e --argjson source "$source_pid" \
    '(.xwayland == false and .parent == "" and .app_id == "native-probe") and ('"$condition"')' > /dev/null || {
    echo "expected $title to satisfy $condition: $("$UMBRIEL" windows --json)"
    exit 1
  }
}

"$UMBRIEL_POINTER_CLIENT" 2560 720 move 400 300
"$UMBRIEL" settle > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/control"
REMAP_ON_STDIN=1 LOG_CONFIGURES=1 APP_ID=native-probe PEER_APP_ID=native-probe FULLSCREEN_OUTPUT=HEADLESS-2 \
  "$UMBRIEL_UNMAP_CLIENT" native-source 480 300 <&8 > "$UMBRIEL_RUNTIME_DIR/source.log" 2>&1 &
await_window native-source
source_pid=$(window_by_title native-source | jq -er '.pid | select(. > 0)')
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
"$UMBRIEL" msg scratchpad-toggle tool > /dev/null
"$UMBRIEL" settle > /dev/null
expect_window native-source '.active and .visible and .scratchpad == "tool"'

# Keep focus on the source while a second process maps with the same app ID.
APP_ID=native-probe "$UMBRIEL_UNMAP_CLIENT" independent-other 320 200 > "$UMBRIEL_RUNTIME_DIR/other.log" 2>&1 &
await_window independent-other
"$UMBRIEL" settle > /dev/null
expect_window independent-other '.pid > 0 and .pid != $source and .scratchpad == "" and .workspace != ""'
expect_window native-source '.active and .visible and .scratchpad == "tool"'

# The first configure and map must both use the scratchpad's output, even with the pointer elsewhere.
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 1920 360
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" workspaces --json | jq -e 'any(.[]; .output == "HEADLESS-2" and .focused)' > /dev/null
expect_window native-source '.active and .visible and .output == "HEADLESS-1"'
printf P >&8
await_window independent-peer
"$UMBRIEL" settle > /dev/null
grep -Fxq 'peer-configured-size=520x340' "$UMBRIEL_RUNTIME_DIR/source.log" || {
  echo "expected the pad's initial floating size"
  cat "$UMBRIEL_RUNTIME_DIR/source.log"
  exit 1
}
expect_window independent-peer '.pid == $source and .floating and .active and .visible and .scratchpad == "tool" and .output == "HEADLESS-1"'
expect_window independent-peer '(.maximized | not) and .x == 40 and .y == 40'
expect_window native-source '.visible and .scratchpad == "tool"'

# A fullscreen output request takes precedence even with the same focused client and rule.
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 400 300
"$UMBRIEL" settle > /dev/null
printf F >&8
await_window independent-fullscreen
"$UMBRIEL" settle > /dev/null
expect_window independent-fullscreen '.pid == $source and .fullscreen and .output == "HEADLESS-2" and .scratchpad == ""'

# A previously mapped toplevel keeps its workspace even if a matching peer now has focus in the pad.
source_id=$(window_by_title native-source | jq -er .id)
"$UMBRIEL" msg window-focus "$source_id" > /dev/null
"$UMBRIEL" msg window-restore-from-scratchpad tool > /dev/null
"$UMBRIEL" settle > /dev/null
home=$(window_by_title native-source | jq -er '.workspace | select(length > 0)')
"$UMBRIEL" msg window-close "$source_id" > /dev/null
await_window_closed native-source
"$UMBRIEL" msg window-focus "$(window_by_title independent-peer | jq -er .id)" > /dev/null
"$UMBRIEL" settle > /dev/null
expect_window independent-peer '.active and .scratchpad == "tool"'
printf r >&8
await_window native-source
"$UMBRIEL" settle > /dev/null
expect_window native-source ".workspace == \"$home\" and .scratchpad == \"\""
echo "native peers inherited the scratchpad while separate processes, explicit fullscreen outputs and remaps stayed outside"
