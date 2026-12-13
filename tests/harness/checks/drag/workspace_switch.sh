#!/usr/bin/env bash
# A held window and its shadow stay outside workspace transitions until drop or cancellation. Other windows still
# hide with their workspace, and cancelling a drag restores the visibility of its source workspace.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/workspace-drag.png"
readonly BLUE='b > 0.8 && r < 0.2 && g < 0.2'

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "stacking"

[animation.windows_in]
enabled = false
[animation.windows_move]
enabled = false
[animation.windows_drag]
physics = false
[animation.workspaces]
enabled = true
duration_ms = 2000
curve = "linear"

[colors]
backdrop = "#000000FF"
shadow = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 1.0
[appearance.shadow]
enabled = true
softness = 24
offset_x = 0
offset_y = 0

[[window_rule]]
match.title = "^workspace-peer$"
default_position = { x = 50, y = 50, anchor = "top_left" }
[[window_rule]]
match.title = "^workspace-drag$"
default_position = { x = 400, y = 200, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" workspace-peer 100 100 > "$UMBRIEL_RUNTIME_DIR/peer.log" 2>&1 &
await_window workspace-peer
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" workspace-drag 400 300 > "$UMBRIEL_RUNTIME_DIR/drag.log" 2>&1 &
await_window workspace-drag
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze

assert_drag() {
  local label=$1 expected=$2 actual r g b
  grim "$IMAGE"
  actual=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox "$BLUE")
  if [[ $actual != "$expected" ]]; then
    echo "$label: dragged content is at $actual, expected $expected"
    exit 1
  fi
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "4x4+${shadow_x}+${shadow_y}")
  if ((g < 40 || r > 5 || b > 5)); then
    echo "$label: dragged shadow disappeared: $r $g $b"
    exit 1
  fi
}

pointer_hold 1280 720 mod logo move 500 300 press 272 move 580 300 -- release 272 mod none
shadow_x=884
shadow_y=300
assert_drag "before switch" "480 200 400 300"
peer_before=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.8 && g < 0.2 && b < 0.2')
if ((peer_before < 9000)); then
  echo "the source workspace's ordinary window was not visible before switching"
  exit 1
fi

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
assert_drag "switch start" "480 200 400 300"
"$UMBRIEL" clock-advance 1000
assert_drag "switch midpoint" "480 200 400 300"
"$UMBRIEL" clock-advance 1000
assert_drag "completed switch with button held" "480 200 400 300"
peer_after=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.8 && g < 0.2 && b < 0.2')
if ((peer_after != 0)); then
  echo "the ordinary window remained visible after its workspace switched away"
  exit 1
fi

# Reverse a switch before it finishes while the same pointer grab stays active.
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" clock-advance 500
assert_drag "return toward source" "480 200 400 300"
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" clock-advance 2000
assert_drag "interrupted switch" "480 200 400 300"
pointer_release
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" settle
assert_drag "dropped on destination" "480 200 400 300"
ws2=$("$UMBRIEL" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .index == 2) | .id')
if ! window_by_title workspace-drag | jq -e --arg ws2 "$ws2" '.workspace == $ws2 and .visible' > /dev/null; then
  echo "the released window did not join the destination workspace"
  exit 1
fi

# A switch without animation also leaves the held window visible. Opening the overview cancels the grab; closing it
# must then hide the window on its inactive source, until that workspace becomes active again.
sed -i '/^\[animation.workspaces\]/,/^\[colors\]/{s/^enabled = true$/enabled = false/;}' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
pointer_hold 1280 720 mod logo move 580 300 press 272 move 660 300 -- release 272 mod none
shadow_x=964
assert_drag "second grab" "560 200 400 300"
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
assert_drag "switch without animation" "560 200 400 300"
"$UMBRIEL" msg overview-open > /dev/null
pointer_release
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" settle
grim "$IMAGE"
cancelled=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox "$BLUE")
if [[ $cancelled != "0 0 0 0" ]]; then
  echo "the cancelled drag stayed visible on an inactive workspace: $cancelled"
  exit 1
fi
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
assert_drag "cancelled window shown on its source" "560 200 400 300"

echo "held windows retain content and shadows across workspace switches, then restore drop or cancellation visibility"
