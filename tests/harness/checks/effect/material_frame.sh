#!/usr/bin/env bash
# Backdrop passes shade the shared frame, then window and overlay passes shade only the client.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
cp "$UMBRIEL_REPO/examples/effects/window/scanlines/shader.glsl" "$UMBRIEL_RUNTIME_DIR/scanlines.glsl"
cat > "$UMBRIEL_RUNTIME_DIR/glass.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return vec4(1, 0, 0, 1); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/blue.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return umbriel_sample(uv).bgra; }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/swap.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv).bgra; }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/green.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv).grba; }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/finish.glsl" <<'GLSL'
vec4 window(vec2 uv) { vec4 c = umbriel_sample(uv); return vec4(c.rg, 0.5, c.a); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/ring.glsl" <<'GLSL'
vec4 border(vec2 uv) { return vec4(0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 2
[appearance.title_bar]
mode = "forced"
height = 40
[colors.title_bar]
background = "#0000000D"
background_unfocused = "#0000000D"
[effects]
in_capture = true
[effects.preset.glass]
kind = "backdrop"
passes = [{ shader = "glass.glsl" }, { shader = "blue.glsl" }]
backdrop_input.include_title_bar = true
[effects.preset.lines]
kind = "window"
passes = [{ shader = "swap.glsl" }, { shader = "scanlines.glsl" }]
[effects.preset.ring]
kind = "border"
shader = "ring.glsl"
overlay = "overlay"
[effects.preset.overlay]
kind = "window"
passes = [{ shader = "green.glsl" }, { shader = "finish.glsl" }]
[[window_rule]]
match.title = "^material-frame$"
default_floating = true
backdrop_effect = "glass"
blur_ignore_alpha = 0.01
window_effect = "lines"
border_effect = "ring"
CONFIG
reload() {
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}
reload
OPAQUE_BUFFER=1 FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" material-frame 400 300 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/client.log" mapped 1
"$UMBRIEL" settle > /dev/null
read -r x y < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "material-frame") | "\(.x) \(.y)"')
image="$UMBRIEL_RUNTIME_DIR/material.png"
grim -o HEADLESS-1 "$image"
pixel() { "$UMBRIEL_PIXEL_PROBE" "$image" pixel "$((x+200))" "$((y+$1))"; }
read -r r g b < <(pixel -4)
((r < 5 && g < 5 && b > 235)) || { echo "expected blue glass on the title bar: $r $g $b"; exit 1; }
# Opaque blue becomes red, then scanlines darken one row in three. The overlay moves red to green and adds blue.
lines=0
for row in 90 91 92; do
  read -r r g b < <(pixel "$row")
  ((r < 5 && b > 124 && b < 132)) || { echo "overlay missing at $row: $r $g $b"; exit 1; }
  if ((g > 212 && g < 222)); then
    lines=$((lines+1))
  elif ((g < 250)); then
    echo "unexpected scanline color at $row: $r $g $b"; exit 1
  fi
done
((lines == 1)) || { echo "expected one dark scanline, got $lines"; exit 1; }
# A time reader in the last pass alone schedules frames. An invalid tail disables the whole preset.
cp "$UMBRIEL_RUNTIME_DIR/scanlines.glsl" "$UMBRIEL_RUNTIME_DIR/static.glsl"
echo 'vec4 window(vec2 uv) { return umbriel_sample(uv) + vec4(0.01 * sin(umbriel_time), 0, 0, 0); }' > "$UMBRIEL_RUNTIME_DIR/scanlines.glsl"
reload
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 1' > /dev/null
echo 'invalid shader' > "$UMBRIEL_RUNTIME_DIR/scanlines.glsl"
reload
"$UMBRIEL" effects --json | jq -e '.presets[] | select(.name == "lines") | .state == "failed"' > /dev/null
cp "$UMBRIEL_RUNTIME_DIR/static.glsl" "$UMBRIEL_RUNTIME_DIR/scanlines.glsl"
reload
"$UMBRIEL" effects --json | jq -e '.presets[] | select(.name == "lines") | .state == "compiled"' > /dev/null
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
echo 'opaque scanlines, overlay order, independent title-bar glass and tail reload verified'
