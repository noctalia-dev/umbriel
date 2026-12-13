#!/usr/bin/env bash
# A closing tile, and a surviving tile held while it waits for its resize, fade where the live tiles stack: under the
# floating windows, on the desktop and in the overview, never over them.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/close-snapshot-stacking.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = false

[layout]
gap = 0

[animation.windows_in]
enabled = false

[animation.windows_move]
enabled = false

[animation.windows_out]
enabled = true
style = "fade"
duration_ms = 4000
curve = "linear"

[animation.overview]
enabled = false

[overview]
titles = false
close_buttons = false
shortcuts = false

[[window_rule]]
match.title = "^stacking-float$"
default_floating = true
default_floating_size = { width = 1.0, height = 1.0 }
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn() {
  local title=$1 color=$2
  FILL_COLOR="$color" RESIZE_FILL_COLOR="$color" "$UMBRIEL_UNMAP_CLIENT" "$title" 600 400 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  for _ in $(seq 100); do
    [[ -n $("$UMBRIEL" windows --json | jq -r --arg t "$title" '.[] | select(.title == $t) | .id') ]] && return 0
    sleep 0.025
  done
  echo "window '$title' never appeared"
  exit 1
}
window_id() { "$UMBRIEL" windows --json | jq -r --arg t "$1" '.[] | select(.title == $t) | .id'; }
leaked() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.25'
}

# Each case: tiles in red, then a blue floating window covering the whole usable area. Halfway through the tile's
# fade no red may show through.
close_under_float() {
  local label=$1 layout=$2 tiles=$3 overview=$4
  "$UMBRIEL" msg workspace-set-layout "$layout" > /dev/null
  for i in $(seq "$tiles"); do
    spawn "stacking-$label-$i" 0xFFFF0000
  done
  spawn stacking-float 0xFF0000FF
  "$UMBRIEL" settle
  if [[ $overview == yes ]]; then
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL" settle
  fi
  local before
  before=$(leaked)
  if ((before != 0)); then
    echo "$label: setup leaks $before red pixels past the floating window"
    exit 1
  fi
  "$UMBRIEL" clock-freeze
  "$UMBRIEL" msg window-close "$(window_id "stacking-$label-1")" > /dev/null
  "$UMBRIEL" clock-advance 2000
  local during
  during=$(leaked)
  if ((during != 0)); then
    echo "$label: a closing tile drew $during red pixels over the floating window"
    exit 1
  fi
  # Clear the workspace on the frozen clock, so the remaining fades end without waiting on the wall clock.
  "$UMBRIEL" msg overview-close > /dev/null
  "$UMBRIEL" msg window-close "$(window_id stacking-float)" > /dev/null
  for i in $(seq 2 "$tiles"); do
    "$UMBRIEL" msg window-close "$(window_id "stacking-$label-$i")" > /dev/null
  done
  "$UMBRIEL" clock-advance 5000
  "$UMBRIEL" clock-resume
  for _ in $(seq 100); do
    [[ $("$UMBRIEL" windows --json | jq length) -eq 0 ]] && break
    sleep 0.025
  done
  "$UMBRIEL" settle
}

close_under_float scrolling-last scrolling 1 no
close_under_float dwindle dwindle 3 no
close_under_float overview dwindle 2 yes

echo "closing tiles and held survivors fade under floating windows, on the desktop and in the overview"
