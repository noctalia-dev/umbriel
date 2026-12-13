#!/usr/bin/env bash
# With effects.border_fade, a border effect leaves with the border color's own transition when focus goes: it draws at
# full strength as the ring starts changing and crossfades out over [animation.border]'s duration and curve, so the
# ring arrives under it instead of being dropped for it. Without the key the effect still leaves the moment the gate
# closes. effect/border.sh owns the focused-only default path.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/effect-border-fade.png"
cat > "$UMBRIEL_RUNTIME_DIR/fade-ring.glsl" <<'GLSL'
vec4 border(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"
[colors.border]
focused = "#FF0000"
unfocused = "#0000FF"
[appearance]
border_width = 6
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[animation]
duration_ms = 1000
curve = "linear"
[animation.windows_in]
enabled = false
[animation.windows_move]
enabled = false
[animation.border]
enabled = true
duration_ms = 1000
curve = "linear"
[effects]
border_fade = true
[effects.preset.fade-ring]
kind = "border"
shader = "fade-ring.glsl"
padding = 20
[[window_rule]]
match.title = "^border-fade-a$"
border_effect = "fade-ring"
default_floating = true
default_position = { x = 200, y = 150, anchor = "top_left" }
[[window_rule]]
match.title = "^border-fade-c$"
border_effect = "fade-ring"
default_floating = true
default_focused = false
default_position = { x = 200, y = 500, anchor = "top_left" }
[[window_rule]]
match.title = "^border-fade-b$"
border_effect = "fade-ring"
default_floating = true
default_position = { x = 700, y = 150, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn() {
  FILL_COLOR=0xFF202020 "$UMBRIEL_UNMAP_CLIENT" "$1" 300 200 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
}
spawn border-fade-a
spawn border-fade-b
"$UMBRIEL" settle > /dev/null

read -r a_id < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "border-fade-a") | .id')
read -r b_id < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "border-fade-b") | .id')
read -r ax ay aw _ < <(window_by_title border-fade-a | jq -r '"\(.x) \(.y) \(.w)"')

# A window that opens without focus never had the effect: it must not fade one out from a full first frame.
"$UMBRIEL" clock-freeze
FILL_COLOR=0xFF202020 "$UMBRIEL_UNMAP_CLIENT" border-fade-c 300 200 > "$UMBRIEL_RUNTIME_DIR/border-fade-c.log" 2>&1 &
await_window border-fade-c
"$UMBRIEL" clock-advance 1
grim "$IMAGE"
read -r cx cy cw _ < <(window_by_title border-fade-c | jq -r '"\(.x) \(.y) \(.w)"')
read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "4x4+$((cx + cw / 2))+$((cy - 14))")
(( g < 20 && r < 20 && b < 20 )) || {
  echo "a window that mapped unfocused painted its effect: $r $g $b"
  exit 1
}
"$UMBRIEL" clock-resume

# The ring sits at the window's outer edge; the preset's padding band is 20 further out.
readonly PAD="4x4+$((ax + aw / 2))+$((ay - 14))"
readonly RING="4x4+$((ax + aw / 2))+$((ay - 3))"

padding() { "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "$PAD"; }
ring() { "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "$RING"; }

"$UMBRIEL" msg window-focus "$a_id" > /dev/null
"$UMBRIEL" settle > /dev/null
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 220 && r < 20 && b < 20 )) || {
  echo "the focused window did not paint its effect in the padding: $r $g $b"
  exit 1
}

# Animation time only moves by clock-advance, so each frame below is a chosen instant of the transition.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$b_id" > /dev/null
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 220 )) || {
  echo "the effect dropped as soon as focus left instead of fading: $r $g $b"
  exit 1
}

"$UMBRIEL" clock-advance 500
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 90 && g < 170 )) || {
  echo "the effect was not about half faded halfway through the transition: $r $g $b"
  exit 1
}
read -r r g b < <(ring)
(( r > 40 && b > 40 && g > 40 )) || {
  echo "halfway through, the ring is not crossfading under the effect: $r $g $b"
  exit 1
}

"$UMBRIEL" clock-advance 600
grim "$IMAGE"
read -r r g b < <(padding)
(( g < 20 && r < 20 && b < 20 )) || {
  echo "the effect outlived the border transition: $r $g $b"
  exit 1
}

# It arrives whole: entering a window never spends the transition dimming its border, and a zero fade never reaches a
# draw (the engine reads a zero fade as "none", which once flashed the effect at full strength for one frame).
"$UMBRIEL" clock-advance 1000
grim "$IMAGE"
read -r r g b < <(padding)
(( g < 20 && r < 20 && b < 20 )) || {
  echo "the effect did not finish leaving: $r $g $b"
  exit 1
}
"$UMBRIEL" msg window-focus "$a_id" > /dev/null
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 220 )) || {
  echo "the effect did not arrive whole on regaining focus: $r $g $b"
  exit 1
}

# The key is opt-in: without it the gate closes at once, as it always has.
sed -i 's/^border_fade = true$/border_fade = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-advance 1000
"$UMBRIEL" clock-resume
"$UMBRIEL" msg window-focus "$a_id" > /dev/null
"$UMBRIEL" settle > /dev/null
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 220 )) || {
  echo "the focused window did not repaint its effect: $r $g $b"
  exit 1
}
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$b_id" > /dev/null
grim "$IMAGE"
read -r r g b < <(padding)
(( g < 20 && r < 20 && b < 20 )) || {
  echo "with border_fade off the effect did not leave at once: $r $g $b"
  exit 1
}
"$UMBRIEL" clock-resume

# An overshooting curve must not blink: the alpha stops at zero the first time it reaches it instead of dipping
# below and coming back up.
sed -i 's/^curve = "linear"$/curve = "ease_out_back"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-focus "$a_id" > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$b_id" > /dev/null
previous=999
for _ in $(seq 1 12); do
  "$UMBRIEL" clock-advance 100
  grim "$IMAGE"
  read -r r g b < <(padding)
  (( g <= previous + 4 )) || {
    echo "an overshooting curve brought the effect back: $g after $previous"
    exit 1
  }
  previous=$g
done
(( previous < 20 )) || {
  echo "the effect did not finish leaving: $previous"
  exit 1
}
"$UMBRIEL" clock-resume

# An effect that stays on unfocused windows is not leaving: border_fade must never fade it out, and a zero fade must
# never clear it.
sed -i 's/^border_fade = false$/border_fade = true\nborder_unfocused = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg window-focus "$a_id" > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$b_id" > /dev/null
"$UMBRIEL" clock-advance 1200
grim "$IMAGE"
read -r r g b < <(padding)
(( g > 220 )) || {
  echo "border_unfocused lost its effect to the fade: $r $g $b"
  exit 1
}
"$UMBRIEL" clock-resume

echo "a border effect fades out with the border color transition, and only when border_fade asks for it"
