#!/usr/bin/env bash
# Real clients map into the scrolling layout and land on the geometry the layout math predicts. The size a view is
# first configured with and the size the layout arranges it to must agree, or windows visibly resize on first paint.
# Reloading the focus policy re-applies it to the focused column, and the floating toggle round trips.
set -euo pipefail

spawn_client() {
  foot --title="harness-$1" sh -c 'sleep 120' > /dev/null 2>&1 &
}

wait_for_windows() {
  local want=$1
  for _ in $(seq 40); do
    if [[ $("$UMBRIEL" windows --json | jq 'length') -eq $want ]]; then
      return 0
    fi
    sleep 0.25
  done
  echo "timed out waiting for $want window(s), saw: $("$UMBRIEL" windows --json)"
  return 1
}

assert_directional_focus() {
  local direction=$1 want_status=$2 want_title=$3 want_stdout=$4 want_stderr=$5
  shift 5
  local stdout="$UMBRIEL_RUNTIME_DIR/directional-focus.out" stderr="$UMBRIEL_RUNTIME_DIR/directional-focus.err"
  local status=0 focused
  "$UMBRIEL" msg "$@" "window-focus-$direction" > "$stdout" 2> "$stderr" || status=$?
  focused=$("$UMBRIEL" focused-window --json | jq -r '.title')
  if [[ $status != "$want_status" || $focused != "$want_title" ||
    $(cat "$stdout") != "$want_stdout" || $(cat "$stderr") != "$want_stderr" ||
    ( -z $want_stdout && -s $stdout ) || ( -z $want_stderr && -s $stderr ) ]]; then
    echo "window-focus-$direction $*: status=$status focus=$focused stdout=[$(cat "$stdout")] stderr=[$(cat "$stderr")]"
    echo "expected status=$want_status focus=$want_title stdout=[$want_stdout] stderr=[$want_stderr]"
    return 1
  fi
}

wait_for_x() {
  local title=$1
  local want=$2
  local message=$3
  local current=0
  for _ in $(seq 40); do
    current=$("$UMBRIEL" windows --json | jq -r --arg title "$title" '.[] | select(.title == $title) | .x')
    [[ $current -eq $want ]] && return 0
    sleep 0.1
  done
  echo "$message, got x=$current"
  return 1
}

# Output is 1280x720 (WLR_HEADLESS_OUTPUTS default mode). With the shipped defaults (gap 8, border 2, no outer border)
# the derived layout metrics are: totalBorderWidth = 2, edgePad = gap + border = 10, totalGap = gap + 2*border = 12,
# viewport = 1280 - 2*edgePad = 1260, height = 720 - 2*edgePad = 700. A 0.5 fraction column is then:
# round(0.5 * (viewport + totalGap)) - totalGap = round(636) - 12 = 624
readonly EXPECT_W=624
readonly EXPECT_H=700
readonly EXPECT_CENTER_X=$(( (1280 - EXPECT_W) / 2 ))

printf '\n[layout.scrolling]\ndefault_extent_fraction = 0.5\ncenter_focused = "never"\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

spawn_client a
wait_for_windows 1

spawn_client b
wait_for_windows 2

windows=$("$UMBRIEL" windows --json)

if ! jq -e 'all(.[]; .floating == false)' <<< "$windows" > /dev/null; then
  echo "expected both windows tiled: $windows"
  exit 1
fi
if ! jq -e 'all(.[]; has("xwayland") and (.xwayland == false))' <<< "$windows" > /dev/null; then
  echo "expected native Wayland windows to report xwayland=false: $windows"
  exit 1
fi


if ! jq -e --argjson w "$EXPECT_W" 'all(.[]; .w == $w)' <<< "$windows" > /dev/null; then
  echo "expected both widths == $EXPECT_W (scrolling 0.5 fraction), got: $(jq -c '[.[].w]' <<< "$windows")"
  exit 1
fi

if ! jq -e --argjson h "$EXPECT_H" 'all(.[]; .h == $h)' <<< "$windows" > /dev/null; then
  echo "expected both heights == $EXPECT_H, got: $(jq -c '[.[].h]' <<< "$windows")"
  exit 1
fi

if ! jq -e '[.[].y] | unique | length == 1' <<< "$windows" > /dev/null; then
  echo "tiled columns should share a top edge, got: $(jq -c '[.[].y]' <<< "$windows")"
  exit 1
fi

if ! jq -e '[.[].x] | unique | length == 2' <<< "$windows" > /dev/null; then
  echo "two columns should occupy distinct x, got: $(jq -c '[.[].x]' <<< "$windows")"
  exit 1
fi

# Reloading the focus policy applies it to the currently focused column.
assert_directional_focus right 1 harness-b "" "error: no focusable window in that direction"
wait_for_x harness-b 646 "expected disabled center_focused to leave the last column at its bounded position"
sed -i 's/center_focused = "never"/center_focused = "always"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
wait_for_x harness-b "$EXPECT_CENTER_X" "enabling center_focused did not center the focused column on reload"
sed -i 's/center_focused = "always"/center_focused = "never"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
wait_for_x harness-b 646 "disabling center_focused did not restore the bounded focused-column position"

# Floating toggle round trip: the focused window flips and comes back.
"$UMBRIEL" msg window-toggle-floating > /dev/null
for _ in $(seq 20); do
  [[ $("$UMBRIEL" windows --json | jq '[.[] | select(.floating)] | length') -eq 1 ]] && break
  sleep 0.2
done
if [[ $("$UMBRIEL" windows --json | jq '[.[] | select(.floating)] | length') -ne 1 ]]; then
  echo "window-toggle-floating did not float the focused window: $("$UMBRIEL" windows --json)"
  exit 1
fi

"$UMBRIEL" msg window-toggle-floating > /dev/null
for _ in $(seq 20); do
  [[ $("$UMBRIEL" windows --json | jq '[.[] | select(.floating)] | length') -eq 0 ]] && break
  sleep 0.2
done
if [[ $("$UMBRIEL" windows --json | jq '[.[] | select(.floating)] | length') -ne 0 ]]; then
  echo "window-toggle-floating did not re-tile the focused window: $("$UMBRIEL" windows --json)"
  exit 1
fi

# An odd effective gap leaves one indivisible pixel between two half-width columns. The layout assigns that pixel to
# one column, so their combined span still fits exactly and changing focus cannot nudge the strip by one pixel.
printf '\n[layout]\ngap = 5\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
odd_ready=false
for _ in $(seq 40); do
  windows=$("$UMBRIEL" windows --json)
  if jq -e '([.[].w] | add) + 9 == 1266' <<< "$windows" > /dev/null; then
    odd_ready=true
    break
  fi
  sleep 0.1
done
if [[ $odd_ready != true ]]; then
  echo "odd-gap columns did not fill the viewport exactly: $windows"
  exit 1
fi
odd_geometry=$(jq -c 'sort_by(.title) | map({title, x, w})' <<< "$windows")
assert_directional_focus left 0 harness-a "" ""
assert_directional_focus left 1 harness-a "" "error: no focusable window in that direction" --json
assert_directional_focus up 1 harness-a "" "error: no focusable window in that direction"
assert_directional_focus down 1 harness-a "" "error: no focusable window in that direction" --json
"$UMBRIEL" settle
left_geometry=$("$UMBRIEL" windows --json | jq -c 'sort_by(.title) | map({title, x, w})')
assert_directional_focus right 0 harness-b null "" --json
"$UMBRIEL" settle
right_geometry=$("$UMBRIEL" windows --json | jq -c 'sort_by(.title) | map({title, x, w})')
if [[ $left_geometry != "$odd_geometry" || $right_geometry != "$odd_geometry" ]]; then
  echo "odd-gap focus shifted window geometry: initial=$odd_geometry left=$left_geometry right=$right_geometry"
  exit 1
fi

echo "2 clients tiled, center_focused reload applies, float round trip, directional IPC status, and odd-gap focus geometry are stable"
