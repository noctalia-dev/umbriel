#!/usr/bin/env bash
# Maximize-to-edges removes a column's borders, not the configured gap between it and a neighboring tiled column.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly FRAME="$UMBRIEL_RUNTIME_DIR/maximized-column-gap.png"
readonly BORDER=5
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 2
outer_border_width = 3
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false
[layout]
mode = "scrolling"
gap = 0
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
center_underfull_strip = false
[output.HEADLESS-1]
workspace_axis = "vertical"
[colors]
backdrop = "#FFFFFFFF"
[colors.border]
focused = "#FF00FFFF"
outer = "#FF00FFFF"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

FOLLOW_CONFIGURES=1 FILL_COLOR=0xFFFF0000 "$UMBRIEL_UNMAP_CLIENT" first 400 300 > "$UMBRIEL_RUNTIME_DIR/first.log" 2>&1 &
await_window first
FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" second 400 300 > "$UMBRIEL_RUNTIME_DIR/second.log" 2>&1 &
await_window second

focus() { "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null; }
toggle() { "$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null; "$UMBRIEL" settle; }

check_gap() {
  local axis=$1 expected=$2 full=$3 first_end second_start actual border_color_start border_color_end
  focus "$full"
  toggle
  if [[ $full == first ]]; then
    focus second
  else
    focus first
  fi
  "$UMBRIEL" settle
  window_by_title "$full" | jq -e '.maximized_to_edges' > /dev/null
  first_end=$(window_by_title first | jq -r --arg axis "$axis" 'if $axis == "horizontal" then .x + .w else .y + .h end')
  second_start=$(window_by_title second | jq -r --arg axis "$axis" 'if $axis == "horizontal" then .x else .y end')
  if [[ $full == first ]]; then
    second_start=$((second_start - BORDER))
  else
    first_end=$((first_end + BORDER))
  fi
  actual=$((second_start - first_end))
  if ((actual != expected)); then
    echo "$axis, $full maximized: expected ${expected}px gap, got ${actual}px"
    exit 1
  fi

  grim -o HEADLESS-1 "$FRAME"
  if [[ $axis == horizontal ]]; then
    border_color_start="1x1+$((first_end - 1))+360"
    border_color_end="1x1+${second_start}+360"
    if ((expected > 0)); then
      assert_region_rgb "$FRAME" "${expected}x1+${first_end}+360" 255 255 255 "configured horizontal gap"
    fi
  else
    border_color_start="1x1+640+$((first_end - 1))"
    border_color_end="1x1+640+${second_start}"
    if ((expected > 0)); then
      assert_region_rgb "$FRAME" "1x${expected}+640+${first_end}" 255 255 255 "configured vertical gap"
    fi
  fi
  if [[ $full == first ]]; then
    assert_region_rgb "$FRAME" "$border_color_start" 255 0 0 "fullscreen-width tile edge"
    assert_region_rgb "$FRAME" "$border_color_end" 255 0 255 "neighbor's border"
  else
    assert_region_rgb "$FRAME" "$border_color_start" 255 0 255 "neighbor's border"
    assert_region_rgb "$FRAME" "$border_color_end" 0 255 0 "fullscreen-width tile edge"
  fi
  focus "$full"
  toggle
}

for axis in horizontal vertical; do
  workspace_axis=vertical
  [[ $axis == vertical ]] && workspace_axis=horizontal
  sed -i "s/^workspace_axis = .*/workspace_axis = \"$workspace_axis\"/" "$UMBRIEL_CONFIG"
  for gap in 0 12; do
    sed -i "s/^gap = .*/gap = $gap/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    "$UMBRIEL" settle
    check_gap "$axis" "$gap" first
    check_gap "$axis" "$gap" second
  done
done

echo "maximized-to-edges columns preserve the configured visible gap on either side in both scrolling directions"
