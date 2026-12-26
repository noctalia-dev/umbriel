#!/usr/bin/env bash
# Regression check: releasing a horizontal scrolling swipe while a previous
# settle motion is active must start smoothly from the dragged position instead
# of dropping releasedScrollOffset or keeping the stale motion via the `same`
# early-return (which causes a twitch / backwards jump).
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

fail() {
  echo "$*" >&2
  exit 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0
workspaces = 2
workspace_axis = "vertical"

[colors]
backdrop = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout]
mode = "scrolling"
gap = 0

[layout.scrolling]
default_extent_fraction = 0.5

[animation]
enabled = true
duration_ms = 1000
curve = "linear"
EOF

"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" swipe-a &
await_window swipe-a

OPAQUE_BUFFER=1 FILL_COLOR=0xFF0000FF RESIZE_FILL_COLOR=0xFF0000FF \
  "$UMBRIEL_UNMAP_CLIENT" swipe-b &
await_window swipe-b

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF00FF RESIZE_FILL_COLOR=0xFFFF00FF \
  "$UMBRIEL_UNMAP_CLIENT" swipe-c &
await_window swipe-c

"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" settle

SHOT="$UMBRIEL_RUNTIME_DIR/swipe-twitch.png"

blue_left() {
  grim "$SHOT"
  local bbox
  bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2' || true)
  if [[ -z "$bbox" ]]; then
    echo ""
    return
  fi
  awk '{ print $1 }' <<< "$bbox"
}

rest_x=$(blue_left)
if [[ -z "$rest_x" ]]; then
  fail "expected swipe-b (blue) to be visible at rest"
fi

# Start a settle motion toward swipe-c (col 2) and freeze mid-flight so
# m_layoutMotion is active and presentedFrom is non-null.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" clock-advance 150

active_x=$(blue_left)
if [[ -z "$active_x" || "$active_x" -eq "$rest_x" ]]; then
  fail "expected active scroll motion before swipe (rest_x=$rest_x active_x=${active_x:-none})"
fi

# Before another arrange flushes m_layoutMotion, perform a swipe gesture that
# drags the strip back right and releases while presentedFrom is still
# non-null and releasedScrollOffset != 0.
# First update locks the horizontal axis (beginScroll); second update drives updateScroll.
# Positive dx drags the strip right (smaller scroll, blue moves right -> higher x).
# At active_x (150ms into 1000ms scroll to col 2), blue is still moving left toward x=0.
# A positive drag of +150 pulls the strip back strongly (blue should jump RIGHT of active_x
# and then settle monotonically LEFT toward target — NOT stay glued to the stale motion).
"$UMBRIEL" swipe-test begin 2000 > /dev/null
"$UMBRIEL" swipe-test update 2010 20 0 > /dev/null
"$UMBRIEL" swipe-test update 2020 150 0 > /dev/null
"$UMBRIEL" swipe-test end 2032 0 > /dev/null
"$UMBRIEL" clock-advance 16

release_x=$(blue_left)
if [[ -z "$release_x" ]]; then
  fail "expected swipe-b (blue) to be visible after swipe release"
fi

# Because the swipe dragged by +150 px while m_layoutMotion was active, the
# release frame must NOT drop releasedScrollOffset or take the `same`
# early-return (which would leave swipe-b continuing along the stale motion
# from active_x=544 to ~534).
# Whether the motion anchors from presentedFrom+releasedScrollOffset or from
# slot+releasedScrollOffset, release_x will diverge sharply from the stale
# continuation (within ~25 px of active_x).
stale_delta=$((release_x - active_x))
if (( stale_delta < 30 )); then
  fail "releasedScrollOffset was dropped / stale motion kept on swipe release: rest_x=$rest_x active_x=$active_x release_x=$release_x (delta=$stale_delta)"
fi

# Verify monotonic progression from release_x toward final settled position.
prev_x=$release_x
direction=0
for step in 1 2 3 4 5 6 7 8; do
  "$UMBRIEL" clock-advance 80
  cur_x=$(blue_left)
  if [[ -z "$cur_x" ]]; then
    continue
  fi
  delta=$((cur_x - prev_x))
  if [[ "$delta" -ne 0 ]]; then
    if [[ "$direction" -eq 0 ]]; then
      direction=$((delta > 0 ? 1 : -1))
    elif (( (delta > 0 ? 1 : -1) != direction )); then
      fail "non-monotonic swipe settle at step $step: prev_x=$prev_x cur_x=$cur_x direction=$direction (active_x=$active_x release_x=$release_x)"
    fi
  fi
  prev_x=$cur_x
done
if [[ "$direction" -eq 0 ]]; then
  fail "expected settle motion after swipe release, but swipe-b stayed stationary (release_x=$release_x)"
fi
