#!/usr/bin/env bash
# A still border, one that holds umbriel_time or whose program never reads it, leaves the window its regular shadow, so
# client commits do not cast it again. Closing casts the shadow anyway, without what the still border draws. The shadow
# of a border that is animated, or whose program reads audio or its previous frame, follows what the program draws. A
# reload that changes which of the two applies repaints the shadow of a window that is already open.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/border-still-shadow.png"
cat > "$UMBRIEL_RUNTIME_DIR/ring.glsl" <<'GLSL'
// Solid red up to 14 px from the client, all of the padding.
vec4 border(vec2 uv) { return umbriel_border_distance(uv) < 14.0 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0); }
GLSL
# The same ring, from a program that reads umbriel_time.
cat > "$UMBRIEL_RUNTIME_DIR/timed.glsl" <<'GLSL'
vec4 border(vec2 uv) {
  float reach = 14.0 + 0.001 * fract(umbriel_time);
  return umbriel_border_distance(uv) < reach ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0);
}
GLSL
# The same ring, from programs that can change without umbriel_time.
cat > "$UMBRIEL_RUNTIME_DIR/audio.glsl" <<'GLSL'
vec4 border(vec2 uv) {
  return umbriel_border_distance(uv) < 14.0 + umbriel_audio_spectrum(0.0) ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0);
}
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/feedback.glsl" <<'GLSL'
vec4 border(vec2 uv) {
  float reach = 14.0 + 0.001 * umbriel_sample_previous(uv).r;
  return umbriel_border_distance(uv) < reach ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0);
}
GLSL
readonly BASE="$UMBRIEL_RUNTIME_DIR/border-still-shadow-base.toml"
cp "$UMBRIEL_CONFIG" "$BASE"

# Selects `border` (empty for none) with `animated`, drawn by `shader`. `fade` makes closing windows fade out, and
# `speed` scales umbriel_time.
configure() {
  local border=$1 animated=$2 shader=${3:-timed} fade=${4:-false} speed=${5:-1.0}
  cp "$BASE" "$UMBRIEL_CONFIG"
  cat >> "$UMBRIEL_CONFIG" <<EOF

[animation]
enabled = $fade
duration_ms = 200
curve = "linear"
[animation.windows_in]
enabled = false
[animation.windows_out]
style = "fade"
[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = true
softness = 24
offset_x = 0
offset_y = 0
[colors]
backdrop = "#000000FF"
shadow = "#00FF00FF"
[effects]
border = "$border"
[effects.preset.ring]
kind = "border"
shader = "$shader.glsl"
padding = 14
animated = $animated
speed = $speed
[[window_rule]]
default_floating = true
default_position = { x = 200, y = 120, anchor = "top_left" }
EOF
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}

open_window() {
  local title=$1
  FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  client=$!
  for _ in $(seq 80); do
    window=$("$UMBRIEL" windows --json | jq -c --arg title "$title" '.[] | select(.title == $title)')
    [[ -n $window ]] && break
    sleep 0.025
  done
  [[ -n $window ]]
  "$UMBRIEL" settle > /dev/null
  read -r x y w h < <(jq -r '"\(.x) \(.y) \(.w) \(.h)"' <<< "$window")
}

close_window() {
  kill "$client"
  wait "$client" 2> /dev/null || true
  "$UMBRIEL" settle > /dev/null
}

# Reads the shadow's green 18 px off each side of the client, and how much of a 2x2 patch 9 px below it the program
# painted.
measure() {
  local at value
  grim "$IMAGE"
  greens=()
  for at in "$((x + w / 2))+$((y + h + 18))" "$((x + w / 2))+$((y - 20))" "$((x - 20))+$((y + h / 2))" \
    "$((x + w + 18))+$((y + h / 2))"; do
    read -r _ value _ < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "2x2+$at")
    greens+=("$value")
  done
  painted=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.9 && g < 0.1' "2x2+$((x + w / 2))+$((y + h + 9))")
}

# Fails unless the ring is painted and each side's shadow is within 2 of the greens in `$2...`.
expect() {
  measure
  expect_measured "$@"
}

# Like expect, for greens already measured.
expect_measured() {
  local what=$1 i
  shift
  local want=("$@")
  for i in "${!want[@]}"; do
    if ((painted != 4 || greens[i] < want[i] - 2 || greens[i] > want[i] + 2)); then
      echo "$what: shadow ${greens[*]} (painted $painted), expected ${want[*]}"
      exit 1
    fi
  done
}

# Closes the open window and measures the start of its fade. A frozen clock ticks one frame, which may precede the unmap,
# and a tick is what starts the fade, so advance the clock once the window is gone.
measure_closing() {
  "$UMBRIEL" clock-freeze > /dev/null
  kill "$client"
  wait "$client" 2> /dev/null || true
  for _ in $(seq 80); do
    "$UMBRIEL" windows --json | jq -e --argjson window "$window" 'all(.[]; .id != $window.id)' > /dev/null && break
    sleep 0.025
  done
  "$UMBRIEL" clock-advance 1 > /dev/null
  measure
  "$UMBRIEL" clock-resume > /dev/null
  "$UMBRIEL" settle > /dev/null
}

configure "" false
open_window plain
measure
plain=("${greens[@]}")
close_window
if ! ((plain[0] > 5)); then
  echo "no shadow below a window without a border effect: ${plain[*]}"
  exit 1
fi

configure ring true
open_window animated
measure
cast=("${greens[@]}")
if ! ((cast[0] > plain[0] + 10 && painted == 4)); then
  echo "an animated border's shadow did not follow what it draws: ${cast[*]} (painted $painted), without ${plain[*]}"
  exit 1
fi
configure ring false
expect "a reload to a still border left the cast shadow" "${plain[@]}"
close_window

open_window still
expect "a still border changed the window's shadow" "${plain[@]}"
configure ring true
expect "a reload to an animated border left the regular shadow" "${cast[@]}"
close_window

configure ring true timed false 0
open_window stopped
expect "a border with speed 0 changed the window's shadow" "${plain[@]}"
close_window

configure ring true ring
open_window timeless
expect "a border whose program never reads umbriel_time changed the window's shadow" "${plain[@]}"
close_window

configure "" false timed true
open_window plain-closing
measure_closing
plain_closing=("${greens[@]}")
if ! ((plain_closing[0] > 5)); then
  echo "no shadow below a closing window without a border effect: ${plain_closing[*]}"
  exit 1
fi
configure ring false timed true
open_window still-closing
measure_closing
expect_measured "a closing window's shadow included its still border" "${plain_closing[@]}"

for program in audio feedback; do
  configure ring false "$program"
  open_window "$program"
  expect "a border whose program reads $program lost its cast shadow" "${cast[@]}"
  close_window
done
echo "a still border kept the regular shadow (${plain[*]}), a changing one cast its own (${cast[*]})"
