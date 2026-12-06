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
EOF
"$UMBRIEL" msg config-reload > /dev/null

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 "$CLIENT" minimize 600 400 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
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
