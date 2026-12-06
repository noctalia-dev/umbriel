#!/usr/bin/env bash
# harness: outputs=2
# Swapping the active workspaces of two outputs exchanges their windows and
# nothing else: every column width, every row split inside a stacked column, and
# each strip's scroll offset arrive on the other output unchanged, which the
# translation of each window box by the output offset observes exactly. Swapping
# back has to land on the original boxes, so an asymmetric transfer fails here
# even when the first swap looked right. Without a follow-warp the pointer and
# seat stay on the invoking output; with one they follow the focused window.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly WORKSPACE="${UMBRIEL_WORKSPACE_CLIENT:-./build-debug/tests/workspace-client}"
readonly OFFSET=1280

accepts() {
  if ! out=$("$UMBRIEL" msg "$@" 2>&1); then
    echo "expected '$*' to be accepted, got: $out"
    exit 1
  fi
}

rejects_with() {
  local action=$1 expected=$2 out=
  if out=$("$UMBRIEL" msg "$action" 2>&1); then
    echo "expected '$action' to fail, got: $out"
    exit 1
  fi
  if [[ $out != *"$expected"* ]]; then
    echo "expected '$action' to report '$expected', got: $out"
    exit 1
  fi
}

spawn_client() {
  foot --title="$1" sh -c 'sleep 120' > /dev/null 2>&1 &
}

field_of() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" \
    '.[] | select(.title == $title) | .[$field]'
}

wait_for_windows() {
  local expected=$1 count=
  for _ in $(seq 40); do
    count=$("$UMBRIEL" windows --json | jq 'length')
    if [[ $count == "$expected" ]]; then
      return 0
    fi
    sleep 0.1
  done
  echo "expected $expected window(s), got $count"
  exit 1
}

wait_for_workspace() {
  local title=$1 expected=$2 actual=
  for _ in $(seq 50); do
    actual=$(field_of "$title" workspace)
    if [[ $actual == "$expected" ]]; then
      return 0
    fi
    sleep 0.1
  done
  echo "expected '$title' on $expected, got $actual"
  exit 1
}

box_of() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" \
    '.[] | select(.title == $title) | "\(.workspace) \(.x) \(.y) \(.w) \(.h)"'
}

# Asserts that `title` sits on `workspace` with its box translated by `dx` from `expected`.
assert_box() {
  local title=$1 workspace=$2 dx=$3 expected=$4 actual=
  actual=$(box_of "$title")
  read -r _ x y w h <<< "$expected"
  local want="$workspace $((x + dx)) $y $w $h"
  if [[ $actual != "$want" ]]; then
    echo "$title: expected '$want', got '$actual'"
    exit 1
  fi
}

workspace_id_named() {
  "$WORKSPACE" --all | awk -F'\t' -v name="$1" '$2 == name { print $1; exit }'
}

# Asserts that exactly `title` on `workspace` holds seat activation and is also
# its workspace's remembered focus.
assert_seat_on() {
  local workspace=$1 title=$2 want="$1 $2" actual=
  for _ in $(seq 50); do
    actual=$("$UMBRIEL" windows --json \
      | jq -r '[.[] | select(.active)] | if length == 1 then "\(.[0].workspace) \(.[0].title)" else "count=\(length)" end')
    if [[ $actual == "$want" ]]; then
      break
    fi
    sleep 0.05
  done
  if [[ $actual != "$want" ]]; then
    echo "expected the activated window to be '$want', got '$actual'"
    exit 1
  fi
  if [[ $(field_of "$title" focused) != true ]]; then
    echo "'$title' holds seat activation but is not its workspace's remembered focus"
    exit 1
  fi
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.5

[animation]
enabled = false

[input.cursor]
follows_focus = false

[output.HEADLESS-1]
position = [0, 0]
workspaces = ["LEFT"]

[output.HEADLESS-2]
position = [1280, 0]
workspaces = ["RIGHT"]
EOF
"$UMBRIEL" msg config-reload > /dev/null

left=$(workspace_id_named LEFT)
right=$(workspace_id_named RIGHT)
if [[ -z $left || -z $right ]]; then
  echo "named workspaces missing: left='$left' right='$right'"
  exit 1
fi
accepts workspace-switch LEFT --output HEADLESS-1

spawn_client stack-top
wait_for_windows 1
spawn_client stack-bottom
wait_for_windows 2
# One column holding an uneven two-row stack, plus a wider second column. Both
# survive only if the transfer replays widths and row weights, not defaults.
accepts window-focus "$(field_of stack-bottom id)"
accepts window-consume-or-expel-left
accepts window-modify-secondary-extent -0.2
spawn_client wide
wait_for_windows 3
accepts window-modify-primary-extent 0.15

accepts workspace-switch RIGHT --output HEADLESS-2
spawn_client lone
wait_for_windows 4
accepts workspace-switch LEFT --output HEADLESS-1
"$UMBRIEL" settle

top_before=$(box_of stack-top)
bottom_before=$(box_of stack-bottom)
wide_before=$(box_of wide)
lone_before=$(box_of lone)
if [[ ${top_before#* } == ${bottom_before#* } ]]; then
  echo "the stack rows were not split unevenly: '$top_before' '$bottom_before'"
  exit 1
fi

accepts workspace-swap-active-output-next
wait_for_workspace stack-top "$right"
"$UMBRIEL" settle
assert_box stack-top "$right" "$OFFSET" "$top_before"
assert_box stack-bottom "$right" "$OFFSET" "$bottom_before"
assert_box wide "$right" "$OFFSET" "$wide_before"
assert_box lone "$left" "-$OFFSET" "$lone_before"

# The directional action reaches the same pair from the other side.
accepts workspace-switch RIGHT --output HEADLESS-2
accepts workspace-swap-active-output-left
wait_for_workspace stack-top "$left"
"$UMBRIEL" settle
assert_box stack-top "$left" 0 "$top_before"
assert_box stack-bottom "$left" 0 "$bottom_before"
assert_box wide "$left" 0 "$wide_before"
assert_box lone "$right" 0 "$lone_before"

# Dwindle keeps a split tree rather than columns, so its ratios only survive if
# the transfer replays the layout's own state instead of rebuilding columns.
accepts workspace-switch RIGHT --output HEADLESS-2
accepts workspace-set-layout dwindle
accepts workspace-switch LEFT --output HEADLESS-1
accepts workspace-set-layout dwindle
accepts window-focus "$(field_of wide id)"
accepts window-modify-primary-extent 0.15
"$UMBRIEL" settle
top_dwindle=$(box_of stack-top)
bottom_dwindle=$(box_of stack-bottom)
wide_dwindle=$(box_of wide)
lone_dwindle=$(box_of lone)

accepts workspace-swap-active-output-next
wait_for_workspace stack-top "$right"
"$UMBRIEL" settle
assert_box stack-top "$right" "$OFFSET" "$top_dwindle"
assert_box stack-bottom "$right" "$OFFSET" "$bottom_dwindle"
assert_box wide "$right" "$OFFSET" "$wide_dwindle"
assert_box lone "$left" "-$OFFSET" "$lone_dwindle"

# Without a follow-warp the pointer and seat stay on the invoking output while
# that output receives the other workspace's remembered focus.
"$POINTER" 2560 720 move 640 360
accepts window-focus "$(field_of lone id)"
assert_seat_on "$left" lone

accepts workspace-swap-active-output-next
wait_for_workspace lone "$right"
assert_seat_on "$left" wide
rejects_with workspace-swap-active-output-left "no output to the left"

# Swap back, opt into follow-warp, and repeat. The original focused window and
# pointer now travel together, preserving the enabled behavior in both
# directions.
accepts workspace-swap-active-output-next
wait_for_workspace lone "$left"
sed -i 's/follows_focus = false/follows_focus = true/' "$UMBRIEL_CONFIG"
accepts config-reload
accepts window-focus "$(field_of lone id)"
assert_seat_on "$left" lone

accepts workspace-swap-active-output-next
wait_for_workspace lone "$right"
assert_seat_on "$right" lone

accepts workspace-swap-active-output-left
wait_for_workspace lone "$left"
assert_seat_on "$left" lone

echo "active workspace swap preserved geometry and kept pointer, seat, and remembered focus consistent with follows_focus"

# Solid clients make movement observable while the animation clock is held between its endpoints.
for id in $("$UMBRIEL" windows --json | jq -r '.[].id'); do
  accepts window-close "$id"
done
wait_for_windows 0
"$POINTER" 2560 720 move 640 360
accepts workspace-set-layout scrolling
"$POINTER" 2560 720 move 1920 360
accepts workspace-set-layout scrolling
sed -i '/^\[animation\]$/,/^\[/{s/^enabled = false/enabled = true/;}' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
gap = 0
[animation.windows_move]
enabled = true
duration_ms = 2000
curve = "linear"
[animation.windows_resize]
enabled = false
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.workspaces]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "off"
[colors]
backdrop = "#000000FF"
[[window_rule]]
match.title = "^swap-red$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^swap-blue$"
default_output = "HEADLESS-2"
EOF
accepts config-reload
for color in red blue; do
  fill=0xFFFF0000
  [[ $color == blue ]] && fill=0xFF0000FF
  FILL_COLOR=$fill RESIZE_FILL_COLOR=$fill "$UMBRIEL_UNMAP_CLIENT" "swap-$color" 300 200 \
    > "$UMBRIEL_RUNTIME_DIR/swap-$color.log" 2>&1 &
  await_window "swap-$color"
done
red_id=$(field_of swap-red id)
blue_id=$(field_of swap-blue id)
shot=$UMBRIEL_RUNTIME_DIR/swap-motion.png

finish_motion() {
  for _ in $(seq 20); do
    "$UMBRIEL" clock-advance 5000
    if timeout 0.3 "$UMBRIEL" settle; then
      return 0
    fi
  done
  echo 'swap setup animations never settled'
  exit 1
}

vertical=false
for phase in windowed one-fullscreen both-fullscreen vertical-fullscreen with-peer; do
  "$UMBRIEL" clock-freeze
  if [[ $phase == one-fullscreen ]]; then
    accepts window-focus "$red_id"
    accepts window-toggle-fullscreen
  elif [[ $phase == both-fullscreen ]]; then
    accepts window-focus "$blue_id"
    accepts window-toggle-fullscreen
  elif [[ $phase == vertical-fullscreen ]]; then
    sed -i 's/^position = \[1280, 0\]$/position = [0, 720]/' "$UMBRIEL_CONFIG"
    accepts config-reload
    vertical=true
  elif [[ $phase == with-peer ]]; then
    FILL_COLOR=0xFF00FF00 RESIZE_FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" swap-peer 300 200 \
      > "$UMBRIEL_RUNTIME_DIR/swap-peer.log" 2>&1 &
    await_window swap-peer
    [[ $(field_of swap-peer workspace) == "$(field_of swap-red workspace)" ]] \
      || { echo 'the comparison peer did not join the fullscreen workspace'; exit 1; }
  fi
  accepts window-focus "$red_id"
  finish_motion
  red_full=false
  blue_full=false
  [[ $phase != windowed ]] && red_full=true
  [[ $phase == both-fullscreen || $phase == vertical-fullscreen || $phase == with-peer ]] && blue_full=true
  [[ $(field_of swap-red fullscreen) == "$red_full" && $(field_of swap-blue fullscreen) == "$blue_full" ]] \
    || { echo "$phase: fullscreen setup failed"; exit 1; }
  red_workspace=$(field_of swap-red workspace)
  blue_workspace=$(field_of swap-blue workspace)
  accepts workspace-swap-active-output-next
  "$UMBRIEL" clock-advance 1000
  grim "$shot"
  read -r _ _ red_mid_w red_mid_h < <("$UMBRIEL_PIXEL_PROBE" "$shot" bbox 'r > 0.9 && g < 0.1 && b < 0.1')
  read -r _ _ blue_mid_w blue_mid_h < <("$UMBRIEL_PIXEL_PROBE" "$shot" bbox 'b > 0.9 && g < 0.1 && r < 0.1')
  "$UMBRIEL" clock-advance 2000
  "$UMBRIEL" settle
  "$UMBRIEL" clock-resume
  grim "$shot"
  for color in red blue; do
    mid_w=$red_mid_w
    mid_h=$red_mid_h
    predicate='r > 0.9 && g < 0.1 && b < 0.1'
    if [[ $color == blue ]]; then
      mid_w=$blue_mid_w
      mid_h=$blue_mid_h
      predicate='b > 0.9 && g < 0.1 && r < 0.1'
    fi
    read -r x y width height < <("$UMBRIEL" windows --json | jq -r --arg title "swap-$color" \
      '.[] | select(.title == $title) | "\(.x) \(.y) \(.w) \(.h)"')
    mid=$mid_w
    extent=$width
    [[ $vertical == true ]] && mid=$mid_h && extent=$height
    if ((mid <= 0 || mid >= extent)); then
      echo "$phase/$color: expected partial movement at half time, got visible span $mid of $extent"
      exit 1
    fi
    actual=$("$UMBRIEL_PIXEL_PROBE" "$shot" bbox "$predicate")
    [[ $actual == "$x $y $width $height" ]] \
      || { echo "$phase/$color: final drawn box $actual differs from $x $y $width $height"; exit 1; }
  done
  [[ $(field_of swap-red fullscreen) == "$red_full" && $(field_of swap-blue fullscreen) == "$blue_full" ]] \
    || { echo "$phase: swapping changed fullscreen state"; exit 1; }
  [[ $(field_of swap-red workspace) == "$blue_workspace" && $(field_of swap-blue workspace) == "$red_workspace" ]] \
    || { echo "$phase: swapping did not exchange the windows' workspaces"; exit 1; }
  assert_seat_on "$blue_workspace" swap-red
done

echo 'workspace swaps animated in windowed and fullscreen states, including vertical outputs and fullscreen peers'
