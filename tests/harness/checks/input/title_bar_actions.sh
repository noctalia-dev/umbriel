#!/usr/bin/env bash
# Title bar click and vertical wheel gestures focus the hovered window and run the configured action.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"

cat >> "$UMBRIEL_CONFIG" << 'EOF'

[layout]
mode = "stacking"
gap = 8

[appearance]
border_width = 0

[appearance.title_bar]
mode = "forced"
height = 28

[appearance.title_bar.actions]
double_click = ""
middle_click = "window-close"
right_click = "window-toggle-pinned"
scroll_up = "window-toggle-maximize"
scroll_down = "window-toggle-maximize"

[keybinds]
"Mod+WheelUp" = "window-focus-left"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

env XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" win-a 400 240 > /dev/null 2>&1 &
await_window win-a
env XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" win-b 400 240 > /dev/null 2>&1 &
await_window win-b
"$UMBRIEL" settle > /dev/null

# Move win-a to the left so both title bars are uncovered, then leave focus on win-b.
win_a=$(title_bar_window win-a)
ax=$(jq -r '.x' <<< "$win_a")
ay=$(jq -r '.y' <<< "$win_a")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((ax + 80))" "$((ay - 14))" press 272 move 120 80 release 272
"$UMBRIEL" settle > /dev/null

win_b=$(title_bar_window win-b)
bx=$(jq -r '.x' <<< "$win_b")
by=$(jq -r '.y' <<< "$win_b")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((bx + 80))" "$((by - 14))" click 272
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-b focused true

# Refresh win-a's bar center.
win_a=$(title_bar_window win-a)
ax=$(jq -r '.x' <<< "$win_a")
ay=$(jq -r '.y' <<< "$win_a")
bar_x=$((ax + 80))
bar_y=$((ay - 14))

# Empty double_click disables the default maximize gesture.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" click 272 click 272
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a focused true
title_bar_wait_field win-a maximized false

# Partial wheel delta on a wheel bind must not leak into title bar accumulation.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 10 10 mod logo axis vertical -9.0 mod none
"$UMBRIEL" settle > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" axis vertical -9.0
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a maximized false

# Partial wheel delta on win-a must not leak into win-b's title bar accumulation.
win_b=$(title_bar_window win-b)
bbx=$(($(jq -r '.x' <<< "$win_b") + 80))
bby=$(($(jq -r '.y' <<< "$win_b") - 14))
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bbx" "$bby" axis vertical -9.0
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-b maximized false

# A second partial scroll on win-a's title bar completes the notch and maximizes win-a. The horizontal travel a
# touchpad interleaves does not restart it.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" axis vertical -9.0 axis horizontal 2.0
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a maximized false
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" axis vertical -9.0
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a maximized true
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 400 14 notch 1
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a maximized false

# Return focus to win-b; scrolling up over win-a's unfocused title bar transfers focus and runs scroll_up.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$((bx + 80))" "$((by - 14))" click 272
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-b focused true

"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" notch -1
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a focused true
title_bar_wait_field win-a maximized true

# Scrolling down over the maximized bar runs scroll_down and restores win-a.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 400 14 notch 1
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a maximized false

# Right-click toggles pin state.
win_a=$(title_bar_window win-a)
bar_x=$(($(jq -r '.x' <<< "$win_a") + 80))
bar_y=$(($(jq -r '.y' <<< "$win_a") - 14))
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" click 273
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-a pinned true

# Middle-click closes win-a.
win_a=$(title_bar_window win-a)
bar_x=$(($(jq -r '.x' <<< "$win_a") + 80))
bar_y=$(($(jq -r '.y' <<< "$win_a") - 14))
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bar_x" "$bar_y" click 274
title_bar_wait_absent win-a

# Default double_click preserves [layout] client_maximize = "edges" semantics.
sed -i 's/mode = "stacking"/mode = "stacking"\nclient_maximize = "edges"/' "$UMBRIEL_CONFIG"
sed -i 's/double_click = ""/double_click = "window-toggle-maximize"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
win_b=$(title_bar_window win-b)
bbx=$(($(jq -r '.x' <<< "$win_b") + 80))
bby=$(($(jq -r '.y' <<< "$win_b") - 14))
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$bbx" "$bby" click 272 click 272
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-b maximized_to_edges true
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 400 14 click 272 click 272
"$UMBRIEL" settle > /dev/null
title_bar_wait_field win-b maximized_to_edges false

echo "title bar click and scroll gestures passed"
