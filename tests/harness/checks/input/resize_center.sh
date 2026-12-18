#!/usr/bin/env bash
# A Mod+Right center click preserves maximize state. A center drag grows a float around its midpoint.
set -euo pipefail

readonly BTN_RIGHT=273 # evdev BTN_RIGHT
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

spawn_client() {
  foot sh -c 'sleep 120' > /dev/null 2>&1 &
}

pointer() {
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" "$@"
}

wait_for_window() {
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') -eq 1 ]] && return 0
    sleep 0.25
  done
  echo "timed out waiting for one window"
  return 1
}

wait_for_floating() {
  local want=$1
  for _ in $(seq 40); do
    [[ $("$UMBRIEL" windows --json | jq -r '.[0].floating') == "$want" ]] && return 0
    sleep 0.1
  done
  echo "timed out waiting for floating=$want: $("$UMBRIEL" windows --json)"
  return 1
}

wait_for_maximized_size() {
  for _ in $(seq 40); do
    local windows width height
    windows=$("$UMBRIEL" windows --json)
    width=$(jq -r '.[0].w' <<< "$windows")
    height=$(jq -r '.[0].h' <<< "$windows")
    (( width >= 1200 && height >= 700 )) && return 0
    sleep 0.1
  done
  echo "timed out waiting for maximized geometry: $("$UMBRIEL" windows --json)"
  return 1
}

center_resize_click() {
  local windows x y
  # Aim at the resting geometry: a float toggle still animates the window toward it, and the edge test reads the
  # presented position.
  "$UMBRIEL" settle
  windows=$("$UMBRIEL" windows --json)
  x=$(jq -r '.[0].x + (.[0].w / 2 | floor)' <<< "$windows")
  y=$(jq -r '.[0].y + (.[0].h / 2 | floor)' <<< "$windows")
  pointer move "$x" "$y" mod logo click "$BTN_RIGHT" mod none
  "$UMBRIEL" settle
}

check_maximized_size_unchanged() {
  local kind=$1 before after before_size after_size
  before=$("$UMBRIEL" windows --json)
  [[ $(jq -r '.[0].maximized_to_edges' <<< "$before") == true ]] || { echo "$kind was not maximized before the center click"; return 1; }
  before_size=$(jq -r '.[0] | "\(.w)x\(.h)"' <<< "$before")
  center_resize_click
  after=$("$UMBRIEL" windows --json)
  after_size=$(jq -r '.[0] | "\(.w)x\(.h)"' <<< "$after")
  if [[ $(jq -r '.[0].maximized_to_edges' <<< "$after") != true || $after_size != "$before_size" ]]; then
    echo "$kind center resize click changed maximized geometry: $before_size to $after_size"
    return 1
  fi
}

floating_box() {
  "$UMBRIEL" windows --json | jq -er '.[0] |
    select(.visible and .floating and ((.maximized or .maximized_to_edges or .fullscreen) | not)) |
    [.id, .x, .y, .w, .h] | @tsv'
}

check_floating_center_drag() {
  local before after id x y w h cx cy new_id nx ny nw nh dx dy
  "$UMBRIEL" settle
  before=$(floating_box) || { echo "expected a restored floating window"; return 1; }
  read -r id x y w h <<< "$before"
  cx=$((x + w / 2))
  cy=$((y + h / 2))
  # Send motion and release together so the anchor must survive until the client commits.
  pointer move "$cx" "$cy" mod logo press "$BTN_RIGHT" move-release "$((cx + 40))" "$cy" "$BTN_RIGHT" mod none
  "$UMBRIEL" settle

  for _ in $(seq 40); do
    after=$(floating_box) || { echo "lost the floating window after the center drag"; return 1; }
    read -r new_id nx ny nw nh <<< "$after"
    [[ $new_id == "$id" ]] || { echo "window changed during the center drag"; return 1; }
    if (( nw > w )); then
      # Compare doubled midpoints to allow half a pixel of rounding for odd client sizes.
      dx=$((2 * (nx - x) + nw - w))
      dy=$((2 * (ny - y) + nh - h))
      if (( dx < -1 || dx > 1 || dy < -1 || dy > 1 )); then
        echo "floating center drag moved the midpoint: $before -> $after"
        return 1
      fi
      return 0
    fi
    sleep 0.1
  done
  echo "timed out waiting for the floating center drag to grow the window: $before -> $after"
  return 1
}

spawn_client
wait_for_window

"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
wait_for_maximized_size
failed=0
check_maximized_size_unchanged tiled || failed=1

"$UMBRIEL" msg window-toggle-floating > /dev/null
wait_for_floating true
# The float toggle preserves maximize state. A second maximize toggle would restore normal size.
wait_for_maximized_size
check_maximized_size_unchanged floating || failed=1

"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
check_floating_center_drag

if (( failed != 0 )); then
  exit 1
fi

echo "center clicks preserve maximize state and a floating center drag grows the window around its midpoint"
