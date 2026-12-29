#!/usr/bin/env bash
# A held layout motion retargeted by a non-waiting motion must release the frozen frame and show the live view again:
# the window content cannot stay masked after the arrange that ends the wait.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly SHOT="$UMBRIEL_RUNTIME_DIR/shot.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#FF00FFFF"

[layout]
mode = "scrolling"
gap = 4

[layout.scrolling]
center_focused = "never"
center_underfull_strip = true

[appearance]
prefer_no_csd = true
border_width = 1
outer_border_width = 0
corner_radius = 12

[appearance.title_bar]
mode = "off"
height = 24

[appearance.shadow]
enabled = false

[animation]
enabled = true
duration_ms = 100
curve = "linear"

[animation.windows_in]
curve = "spring:1,5625"

[animation.windows_move]
curve = "spring:1,5000"

[animation.windows_resize]
curve = "spring:1,5625"

[[window_rule]]
default_maximize_to_edges = true
default_scrolling_extent = 1.0
EOF
"$UMBRIEL" msg config-reload > /dev/null

set_mode() {
  case "$1" in
    on) "$UMBRIEL" config set appearance.title_bar.mode "'on'" > /dev/null ;;
    off) "$UMBRIEL" config unset appearance.title_bar.mode > /dev/null ;;
  esac
}

red_count() {
  grim "$SHOT"
  "$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'r > 0.6 && g < 0.2 && b < 0.2'
}

expect_red() {
  local label=$1 count
  count=$(red_count)
  if ((count < 800000)); then
    echo "$label: window content is invisible (red=$count)"
    exit 1
  fi
}

"$UMBRIEL" clock-freeze > /dev/null
readonly FIFO="$UMBRIEL_RUNTIME_DIR/control"
mkfifo "$FIFO"
exec {control_fd}<>"$FIFO"
FILL_COLOR=0xFFFF0000 FOLLOW_CONFIGURES=1 RESIZE_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" lone 1280 720 < "$FIFO" > "$UMBRIEL_RUNTIME_DIR/lone.log" 2>&1 &
await_window lone
"$UMBRIEL" clock-advance 1500 > /dev/null
expect_red "before the title bar toggles"

# Turning the title bar on starts a position-only motion: the layout box moves down 24px at the same size.
set_mode on
"$UMBRIEL" clock-advance 30 > /dev/null
expect_red "while the opened title bar moves in"

# Turning it off while that motion is running and the client holds its configure makes the next arrange wait: the
# live view is masked behind a held snapshot.
set_mode off
"$UMBRIEL" clock-advance 1 > /dev/null
expect_red "while the held snapshot covers the live view"

# Turning it on again while the hold is active retargets it with a position-only motion, so applyTiledMotion takes
# wait=false. The hold must still be released and the live view unmasked before the new timelines take over.
set_mode on
"$UMBRIEL" clock-advance 1 > /dev/null
expect_red "right after the hold is retargeted without waiting"

"$UMBRIEL" clock-advance 1500 > /dev/null
expect_red "after the motion settles"

echo "the held motion unmasked the live view when it was retargeted without waiting"
