#!/usr/bin/env bash
# A native tear-off attached to a pointer drag must stay out of the source's single-window scratchpad.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[[scratchpad]]
name = "tool"
[[window_rule]]
match.title = "^toplevel-drag-source$"
default_floating = true
[[window_rule]]
match.title = "^toplevel-drag-window$"
inherit_scratchpad = true
default_focused = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

log="$UMBRIEL_RUNTIME_DIR/drag.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/control"
"$UMBRIEL_DRAG_CLIENT" toplevel same-app <&8 > "$log" 2>&1 &
await_lines "$log" ready 1
await_window toplevel-drag-source
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
"$UMBRIEL" msg scratchpad-window-show-next tool > /dev/null
"$UMBRIEL" settle > /dev/null
source_window=$(window_by_title toplevel-drag-source)
jq -e '.visible and .active and .scratchpad == "tool"' <<< "$source_window" > /dev/null
read -r x y < <(jq -r '[.x + (.w / 2 | floor), .y + (.h / 2 | floor)] | @tsv' <<< "$source_window")
pointer_hold 1280 720 move "$x" "$y" press 272 -- move 900 450 mark moved hold release 272
await_lines "$log" tear-off-mapped 1
pointer_step moved
"$UMBRIEL" settle > /dev/null
window_by_title toplevel-drag-window | jq -e --argjson source "$source_window" '
  .pid == $source.pid and .app_id == $source.app_id and .parent == "" and
  .scratchpad == "" and .workspace != "" and .visible
' > /dev/null || {
  echo "expected an independent visible tear-off on the workspace: $("$UMBRIEL" windows --json)"
  exit 1
}
pointer_release
echo "a same-app toplevel drag bypassed scratchpad inheritance"
