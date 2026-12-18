#!/usr/bin/env bash
# A minimizing floating window fades out while its drawn box shrinks toward the bottom center of the output, and a
# restore grows it back. Its layout position never moves, no lifecycle shader runs, and the fading window takes no input.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly BTN_LEFT=272 # evdev BTN_LEFT
readonly SHOT="$UMBRIEL_RUNTIME_DIR/minimize.png"

# A windows_in preset that paints green: any green mid-fade means the opening slot ran on a minimize.
cat > "$UMBRIEL_RUNTIME_DIR/green.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    return vec4(0.0, 1.0, 0.0, 1.0);
}
GLSL
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "stacking"

[effects.preset.green]
kind = "animation"
shader = "green.glsl"

[animation.windows_in]
duration_ms = 1
curve = "linear"
effect = "green"

[animation.windows_minimize]
duration_ms = 2000
curve = "linear"
scale = 0.5

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.title_bar]
mode = "off"

[appearance.shadow]
enabled = false

[[window_rule]]
match.title = "^successor$"
default_position = { x = 400, y = 160, anchor = "top_left" }

[[window_rule]]
match.title = "^disjoint$"
default_position = { x = 960, y = 180, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 "$CLIENT" minimize 600 400 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
readonly MINIMIZE_PID=$!
await_window minimize
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze

field() { window_by_title minimize | jq -r ".$1"; }
# The drawn box "x y w h" of the red window; faint enough to catch a quarter-faded frame.
drawn() { grim "$SHOT"; "$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08'; }
expect_drawn() {
  local x y w h
  read -r x y w h <<< "$(drawn)"
  if (( x < $1 - 4 || x > $1 + 4 || y < $2 - 4 || y > $2 + 4 || w < $3 - 4 || w > $3 + 4 || h < $4 - 4 || h > $4 + 4 ))
  then
    echo "$5: drawn at [$x $y $w $h], expected [$1 $2 $3 $4]"
    exit 1
  fi
  if (( $("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g>0.3&&r<0.1&&b<0.1' | awk '{ print $1 }') > 10 )); then
    echo "$5: the windows_in preset ran on a minimize fade"
    exit 1
  fi
}
expect_hidden() {
  if (( $("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'r>0.1&&g<0.08&&b<0.08' | awk '{ print $1 }') > 10 )); then
    echo "$1: the window is still drawn"
    exit 1
  fi
}

read -r rest_x rest_y <<< "$(field x) $(field y)"
expect_drawn 340 160 600 400 "at rest"

# Scale 0.5 about the bottom center (640, 720) collapses [340 160 600 400] to [490 440 300 200]; a quarter in, the box
# is 3/4 of the way back to rest.
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 500
expect_drawn 378 230 525 350 "minimizing"
if [[ "$(field minimized) $(field x) $(field y)" != "true $rest_x $rest_y" ]]; then
  echo "a minimizing window must report minimized at its resting position: $(window_by_title minimize)"
  exit 1
fi

# The fading window is already minimized: a click on it must neither focus nor restore it.
"$POINTER" 1280 720 move 640 360
"$POINTER" 1280 720 click "$BTN_LEFT"
"$UMBRIEL" clock-advance 2000
grim "$SHOT"
expect_hidden "minimized"
if [[ "$(field minimized) $(field focused)" != "true false" ]]; then
  echo "a click on the fading window reached it: $(window_by_title minimize)"
  exit 1
fi

# A restore grows back along the same path and lands on the resting box.
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 500
expect_drawn 453 370 375 250 "restoring"
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "restored"

# A restore mid-minimize reverses from where the window is drawn and still lands on the resting box.
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 500
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "restored mid-minimize"

# Scale 1.0 is a plain fade: the box stays where it rests.
sed -i 's/^scale = 0.5$/scale = 1.0/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 500
expect_drawn 340 160 600 400 "fading at scale 1.0"

# Sample the overlap where raising the successor would hide the outgoing window.
"$UMBRIEL" clock-advance 2000
readonly SUCCESSOR_LOG="$UMBRIEL_RUNTIME_DIR/successor.log"
LOG_POINTER_INPUT=1 "$UMBRIEL_SEAT_LOG_CLIENT" successor > "$SUCCESSOR_LOG" 2>&1 &
await_window successor
"$UMBRIEL" clock-advance 2000
sample() {
  grim "$SHOT"
  "$UMBRIEL_PIXEL_PROBE" "$SHOT" pixel "$1" "$2"
}
readonly SUCCESSOR_RGB="$(sample 640 360)"
read -r successor_red _ successor_blue <<< "$SUCCESSOR_RGB"
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "restored above successor"

"$UMBRIEL" msg window-minimize > /dev/null
if [[ "$(window_by_title successor | jq -r .focused)" != true ]]; then
  echo "the successor did not receive focus at the start of the fade"
  exit 1
fi
expect_overlap_fade() {
  local red blue
  read -r red _ blue < <(sample 640 360)
  if (( red < successor_red + 25 || blue < 25 || blue > successor_blue - 25 )); then
    echo "$1: the outgoing fade did not composite over the successor: red=$red blue=$blue"
    exit 1
  fi
}
"$UMBRIEL" clock-advance 1000
expect_overlap_fade "automatic focus handoff"

# The fading frame is visible but lets the pointer reach the successor under it.
"$POINTER" 1280 720 move 640 360 click "$BTN_LEFT"
await_lines "$SUCCESSOR_LOG" 'pointer-button code=272 state=pressed' 1
"$UMBRIEL" clock-advance 2000
if [[ "$(sample 640 360)" != "$SUCCESSOR_RGB" ]]; then
  echo "the outgoing window remained visible after the fade"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input.focus]
follows_mouse = "sloppy"
hover_raises = false
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 2000
OPAQUE_BUFFER=1 FILL_COLOR=0xFF00FF00 "$CLIENT" disjoint 160 100 > "$UMBRIEL_RUNTIME_DIR/disjoint.log" 2>&1 &
await_window disjoint
"$UMBRIEL" clock-advance 2000

minimize_below_disjoint() {
  "$POINTER" 1280 720 move 980 360 move 360 250
  if [[ "$(field focused)" != true ]]; then
    echo "hover did not focus the outgoing window under the disjoint window"
    exit 1
  fi
  "$UMBRIEL" msg window-minimize > /dev/null
  if [[ "$(window_by_title successor | jq -r .focused)" != true ]]; then
    echo "hover history did not select the overlapping successor"
    exit 1
  fi
}
minimize_below_disjoint
"$UMBRIEL" clock-advance 1000
expect_overlap_fade "disjoint window stacked above outgoing window"

# An explicit restore raises its own window even while the previous window is still fading.
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" msg window-restore-minimized > /dev/null
if [[ "$(sample 640 360)" != "$SUCCESSOR_RGB" ]]; then
  echo "the explicit restore stayed below an earlier outgoing fade"
  exit 1
fi

# If the outgoing window goes away before the fade ends, the focused successor still rises above the third window.
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" msg window-focus "$(window_by_title disjoint | jq -r .id)" > /dev/null
minimize_below_disjoint
if [[ "$(sample 1000 240)" != "0 255 0" ]]; then
  echo "the successor was raised before the handoff fade ended"
  exit 1
fi
kill "$MINIMIZE_PID"
await_window_closed minimize
if [[ "$(sample 1000 240)" != "$SUCCESSOR_RGB" ]]; then
  echo "the successor stayed below the third window after the outgoing window closed"
  exit 1
fi

# A above B above C. Unmap B with both minimize fades in flight.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[[window_rule]]
match.title = "^chain-[abc]$"
default_position = { x = 340, y = 160, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
spawn_chain() {
  OPAQUE_BUFFER=1 FILL_COLOR="$2" "$CLIENT" "chain-$1" 600 400 > "$UMBRIEL_RUNTIME_DIR/chain-$1.log" 2>&1 &
  await_window "chain-$1"
  "$UMBRIEL" msg window-focus "$(window_by_title "chain-$1" | jq -r .id)" > /dev/null
  "$UMBRIEL" clock-advance 2000
}
spawn_chain c 0xFF0000FF
spawn_chain b 0xFF00FF00
readonly CHAIN_B_ID="$(window_by_title chain-b | jq -r .id)"
spawn_chain a 0xFFFF0000

"$UMBRIEL" msg window-minimize > /dev/null
[[ "$(window_by_title chain-b | jq -r .focused)" == true ]]
"$UMBRIEL" clock-advance 500
"$UMBRIEL" msg window-minimize > /dev/null
[[ "$(window_by_title chain-c | jq -r .focused)" == true ]]
"$UMBRIEL" clock-advance 500
before="$(sample 640 360)"
read -r red _ _ <<< "$before"
if (( red < 25 )); then
  echo "chain: outgoing A was already hidden before B unmapped: $before"
  exit 1
fi
"$UMBRIEL" msg window-close "$CHAIN_B_ID" > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/chain-b.log" "unmapped" 1
await_window_closed chain-b
after="$(sample 640 360)"
echo "chain: before B unmaps RGB=[$before]; after B unmaps at the same frozen time RGB=[$after]"
read -r red _ blue <<< "$after"
if (( red < 25 || blue < 25 )); then
  echo "chain: the early unmap of B hid A's still-running fade over C"
  exit 1
fi
"$UMBRIEL" clock-advance 1000
if [[ "$(sample 640 360)" != "0 0 255" ]]; then
  echo "chain: the last outgoing fade did not settle over the focused successor"
  exit 1
fi
