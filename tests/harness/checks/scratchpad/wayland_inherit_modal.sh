#!/usr/bin/env bash
# The focused dialog owns the app ID, while its parent owns the scratchpad entry.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[input.focus]
follows_mouse = "off"
[[scratchpad]]
name = "tool"
layout.mode = "dwindle"
[[window_rule]]
match.title = "^independent-peer$"
inherit_scratchpad = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec 8<> "$UMBRIEL_RUNTIME_DIR/control"
TRANSIENT_SUITE=1 TRANSIENT_MODAL=1 APP_ID=dialog-probe PEER_APP_ID=dialog-probe \
  "$UMBRIEL_UNMAP_CLIENT" modal-dialog 240 160 <&8 > "$UMBRIEL_RUNTIME_DIR/dialog.log" 2>&1 &
await_window modal-dialog
"$UMBRIEL" settle > /dev/null
parent=$(window_by_title transient-parent | jq -er '.id | select(length > 0)')
"$UMBRIEL" msg window-focus "$parent" > /dev/null
"$UMBRIEL" msg window-move-to-scratchpad tool > /dev/null
"$UMBRIEL" msg scratchpad-toggle tool > /dev/null
"$UMBRIEL" settle > /dev/null
window_by_title modal-dialog | jq -e --arg parent "$parent" \
  '.active and .parent == $parent and .scratchpad == "tool"' > /dev/null || {
  echo "expected the attached dialog to hold focus: $("$UMBRIEL" windows --json)"
  exit 1
}

printf P >&8
await_window independent-peer
"$UMBRIEL" settle > /dev/null
window_by_title independent-peer | jq -e \
  '.parent == "" and .active and .visible and .scratchpad == "tool"' > /dev/null || {
  echo "peer did not follow the focused dialog: $("$UMBRIEL" windows --json)"
  exit 1
}
echo "an independent peer followed the focused attached dialog into its parent's scratchpad"
