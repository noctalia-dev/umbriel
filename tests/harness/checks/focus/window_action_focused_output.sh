#!/usr/bin/env bash
# harness: outputs=2
# With follows_mouse off, the pointer can rest on another output than the focused window. Window actions from a keybind
# must act on the window wearing the focus ring, not on the window last focused on the pointer's output, and
# directional window moves must step from the focused window's output.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input.focus]
follows_mouse = "off"

[output.HEADLESS-1]
position = [0, 0]
scale = 1

[output.HEADLESS-2]
position = [1280, 0]
scale = 1

[[window_rule]]
match.title = "^action-left$"
default_output = "HEADLESS-1"

[[window_rule]]
match.title = "^action-right$"
default_output = "HEADLESS-2"
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$CLIENT" action-left 600 400 > "$UMBRIEL_RUNTIME_DIR/action-left.log" 2>&1 &
await_window action-left
"$CLIENT" action-right 600 400 > "$UMBRIEL_RUNTIME_DIR/action-right.log" 2>&1 &
await_window action-right
"$UMBRIEL" settle

# Park the pointer on HEADLESS-2, then focus the window on HEADLESS-1 without moving it.
"$POINTER" 2560 720 move 1920 360
"$UMBRIEL" msg window-focus "$(window_by_title action-left | jq -r .id)" > /dev/null
"$UMBRIEL" settle
window_by_title action-left | jq -e '.active and .output == "HEADLESS-1"' > /dev/null \
  || { echo "action-left is not focused on HEADLESS-1: $("$UMBRIEL" windows --json)"; exit 1; }
"$UMBRIEL" workspaces --json | jq -e 'any(.[]; .focused and .output == "HEADLESS-2")' > /dev/null \
  || { echo "pointer left HEADLESS-2: $("$UMBRIEL" workspaces --json)"; exit 1; }

"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
window_by_title action-left | jq -e '.fullscreen' > /dev/null \
  || { echo "fullscreen missed the focused window: $("$UMBRIEL" windows --json)"; exit 1; }
window_by_title action-right | jq -e '.fullscreen | not' > /dev/null \
  || { echo "fullscreen hit the pointer output's window: $("$UMBRIEL" windows --json)"; exit 1; }
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle

# Right of HEADLESS-1 is HEADLESS-2; right of the pointer's output there is nothing.
"$UMBRIEL" msg window-move-to-output-right > /dev/null
"$UMBRIEL" settle
window_by_title action-left | jq -e '.output == "HEADLESS-2"' > /dev/null \
  || { echo "window-move-to-output-right did not step from the focused window: $("$UMBRIEL" windows --json)"; exit 1; }

# Move it back with the cycle variant: next from the window's HEADLESS-2 wraps to HEADLESS-1. With the pointer parked
# on HEADLESS-1, stepping from the pointer would pick HEADLESS-2 instead.
"$POINTER" 2560 720 move 640 360
"$UMBRIEL" msg window-move-to-output-next > /dev/null
"$UMBRIEL" settle
window_by_title action-left | jq -e '.output == "HEADLESS-1"' > /dev/null \
  || { echo "window-move-to-output-next did not step from the focused window: $("$UMBRIEL" windows --json)"; exit 1; }

# Focus action-right on HEADLESS-2 with the pointer still on HEADLESS-1: left of HEADLESS-2 is HEADLESS-1, left of
# the pointer's output is nothing.
"$UMBRIEL" msg window-focus "$(window_by_title action-right | jq -r .id)" > /dev/null
"$UMBRIEL" msg output-focus-left > /dev/null
"$UMBRIEL" settle
window_by_title action-left | jq -e '.active' > /dev/null \
  || { echo "output-focus-left did not step from the focused window: $("$UMBRIEL" windows --json)"; exit 1; }

# Pointer now on HEADLESS-1 (output focus warps it). Park it on HEADLESS-2, focus is on HEADLESS-1: next is HEADLESS-2.
"$POINTER" 2560 720 move 1920 360
"$UMBRIEL" msg output-focus-next > /dev/null
"$UMBRIEL" settle
window_by_title action-right | jq -e '.active' > /dev/null \
  || { echo "output-focus-next did not step from the focused window: $("$UMBRIEL" windows --json)"; exit 1; }

echo "window actions followed keyboard focus across outputs"
