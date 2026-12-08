#!/usr/bin/env bash
# harness: outputs=2
# Output-bound absolute motion must reach the requested client-local position, independent of the layout bounds.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[input.focus]
follows_mouse = "off"
[output.HEADLESS-1]
position = [0, 0]
scale = 1
[output.HEADLESS-2]
position = [-320, -720]
scale = 1
[[window_rule]]
match.title = "^pointer-output-one$"
default_output = "HEADLESS-1"
default_fullscreen = true
[[window_rule]]
match.title = "^pointer-output-two$"
default_output = "HEADLESS-2"
default_fullscreen = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

for title in pointer-output-one pointer-output-two; do
  "$UMBRIEL_SEAT_LOG_CLIENT" "$title" > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
done
for _ in $(seq 80); do
  [[ $("$UMBRIEL" windows --json | jq '[.[] | select(.fullscreen)] | length') == 2 ]] && break
  sleep 0.025
done
"$UMBRIEL" settle
[[ $("$UMBRIEL" windows --json | jq '[.[] | select(.fullscreen)] | length') == 2 ]] || {
  echo "the two fullscreen pointer observers did not map"
  exit 1
}

click_at() {
  local title=$1 x=$2 y=$3 width=$4 height=$5
  shift 5
  local log=$UMBRIEL_RUNTIME_DIR/$title.log count actual
  count=$(events "$log" press-position)
  "$UMBRIEL_POINTER_CLIENT" "$width" "$height" "$@" click 272
  await_events "$log" press-position "$((count + 1))" "$title"
  actual=$(rg '^press-position ' "$log" | tail -1)
  [[ $actual == "press-position x=$x y=$y" ]] || {
    echo "$title: expected a click at $x,$y, got $actual"
    exit 1
  }
}

# Exercise a negative vertical origin, a gap between outputs, and fractional scaling.
for layout in vertical separated scaled; do
  case $layout in
    vertical) position='[-320, -720]'; scale=1 ;;
    separated) position='[6000, 0]'; scale=1 ;;
    scaled) position='[6000, 0]'; scale=1.25 ;;
  esac
  sed -i "/^\[output.HEADLESS-2\]/,/^\[/{s/^position = .*/position = $position/; s/^scale = .*/scale = $scale/;}" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
  outputs=$("$UMBRIEL" outputs --json)
  read -r width height < <(jq -r '.[] | select(.name == "HEADLESS-2") | "\(.logical_size.width) \(.logical_size.height)"' <<< "$outputs")
  echo "checking $layout output mapping (${width}x$height)"
  click_at pointer-output-two 100 150 "$width" "$height" output HEADLESS-2 move 100 150
  click_at pointer-output-two "$((width - 100))" "$((height - 100))" "$width" "$height" \
    output HEADLESS-2 move "$((width - 100))" "$((height - 100))"
  click_at pointer-output-one 100 150 1280 720 output HEADLESS-1 move 100 150

  # An unbound device still spans the entire layout after a bound device is destroyed.
  read -r layout_width layout_height x y < <(jq -r '
    (map(.position.x) | min) as $left |
    (map(.position.y) | min) as $top |
    (map(.position.x + .logical_size.width) | max) as $right |
    (map(.position.y + .logical_size.height) | max) as $bottom |
    .[] | select(.name == "HEADLESS-2") |
    "\($right - $left) \($bottom - $top) \(.position.x - $left + 100) \(.position.y - $top + 150)"
  ' <<< "$outputs")
  click_at pointer-output-two 100 150 "$layout_width" "$layout_height" move "$x" "$y"
done

echo 'virtual pointers use their requested output while unbound pointers retain layout-wide coordinates'
