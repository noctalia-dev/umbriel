#!/usr/bin/env bash
# harness: outputs=2
# zoom-in magnifies the output about the pointer, follows the pointer, keeps its focus when the output moves in the
# layout or the renderer is recovered, and zoom-reset restores the plain frame. A
# screen effect paints red left of x = 640 and blue right of it; the zoom runs after it and moves that edge.
set -euo pipefail
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/zoom.png"
cat > "$UMBRIEL_RUNTIME_DIR/halves.glsl" <<'GLSL'
vec4 screen(vec2 uv) { return uv.x < 0.5 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input.cursor]
hide_timeout_ms = 0
[effects]
screen = "halves"
in_capture = true
[effects.preset.halves]
kind = "screen"
shader = "halves.glsl"
[output."HEADLESS-1"]
position = [0, 0]
[output."HEADLESS-2"]
position = [1280, 0]
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Prints "red", "blue", or the raw channels of the pixel at ($1, 360).
color_at() {
  local r g b
  grim -s 1 -o HEADLESS-1 "$IMAGE"
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$1" 360)
  if (( r > 200 && b < 50 )); then echo red; elif (( b > 200 && r < 50 )); then echo blue; else echo "$r $g $b"; fi
}
expect() {
  local got
  got=$(color_at "$1")
  if [[ "$got" != "$2" ]]; then
    echo "$3: pixel $1 is $got, expected $2"
    exit 1
  fi
}

"$UMBRIEL_POINTER_CLIENT" 2560 720 move 400 360 > /dev/null
"$UMBRIEL" settle > /dev/null
expect 670 blue "unzoomed frame"

# At 1.25x about x = 400 the edge moves to 400 + 240 * 1.25 = 700.
"$UMBRIEL" msg zoom-in > /dev/null
"$UMBRIEL" settle > /dev/null
expect 670 red "zoom-in did not magnify about the pointer"
expect 720 blue "zoom-in magnified past the step"

# About x = 900 the edge moves to 900 - 260 * 1.25 = 575.
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 900 360 > /dev/null
"$UMBRIEL" settle > /dev/null
expect 600 blue "the zoom did not follow the pointer"

"$UMBRIEL" msg zoom-reset > /dev/null
"$UMBRIEL" settle > /dev/null
expect 600 red "zoom-reset left the output magnified"

# Zoomed about x = 400 again, the pointer leaves for HEADLESS-2 and HEADLESS-1 moves: the focus is output-relative, so
# the edge stays at 700 instead of the output sampling past its own frame.
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 400 360 > /dev/null
"$UMBRIEL" msg zoom-in > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2560 720 move 1600 360 > /dev/null
"$UMBRIEL_OUTPUT_MANAGEMENT_CLIENT" apply enable HEADLESS-1 2560 0 > /dev/null
"$UMBRIEL" settle > /dev/null
expect 670 red "moving the zoomed output lost its focus"
expect 720 blue "moving the zoomed output changed its magnification"

# A recovered renderer recompiles the zoom program instead of leaving the output unmagnified.
"$UMBRIEL" renderer-recover > /dev/null
for _ in $(seq 100); do
  grep -q "renderer recreated" "$UMBRIEL_LOG" && break
  sleep 0.02
done
"$UMBRIEL" settle > /dev/null
expect 670 red "renderer recovery dropped the zoom"
