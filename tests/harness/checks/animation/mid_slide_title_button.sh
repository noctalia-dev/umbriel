#!/usr/bin/env bash
# Clicking a title bar close button during a workspace slide must hit-test
# against the window's presented position rather than its resting scene node
# coordinates.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0
workspaces = 2
workspace_axis = "horizontal"

[layout]
mode = "scrolling"
gap = 0

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.title_bar]
mode = "forced"
height = 28
button_position = "left"

[animation]
enabled = true

[animation.workspaces]
duration_ms = 1000
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle

foot --title=slide-close-btn sh -c 'sleep 120' > /dev/null 2>&1 &
await_window slide-close-btn

read -r win_x win_y <<< "$(window_by_title slide-close-btn | jq -r '"\(.x) \(.y)"')"

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle

# Freeze 750 ms into a 1000 ms horizontal slide into workspace 2:
# workspace 2 is shifted right by +320 px on a 1280 px output, so the
# left-aligned close button sits at x = win_x + 320 + 14.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" clock-advance 750

click_x=$((win_x + 320 + 14))
click_y=$((win_y - 14))
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$click_x" "$click_y" press "$BTN_LEFT" release "$BTN_LEFT"

"$UMBRIEL" clock-advance 1000
"$UMBRIEL" clock-resume
"$UMBRIEL" settle

await_window_closed slide-close-btn
echo "mid-slide title bar close button click closed window at presented position ($click_x, $click_y)"
