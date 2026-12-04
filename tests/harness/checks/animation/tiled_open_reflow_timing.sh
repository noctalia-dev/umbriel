#!/usr/bin/env bash
# A tiled opener starts its windows_in in its final slot on the same tick established neighbours begin their
# windows_move reflow, once the resized neighbour and the opener have redrawn at their slots. Both clocks run
# independently: the opener is already visible while the neighbour is mid-reflow, and still mid-fade after that
# shorter reflow has settled. An opener that takes the whole width through default_maximize reflows them on that same
# clock. A further opening during the resize crossfade keeps the established neighbour fully opaque.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/tiled-open-reflow.png"
readonly BASE_CONFIG="$UMBRIEL_RUNTIME_DIR/base-config.toml"
cp "$UMBRIEL_CONFIG" "$BASE_CONFIG"

# Keep most of the opener transparent during windows_in so the established tile stays observable behind it. A blue
# strip near the bottom exposes the opener's own progress before the fully blue client replaces it at completion.
cat > "$UMBRIEL_RUNTIME_DIR/open-marker.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    if (uv.y < 0.8) {
        return vec4(0.0);
    }
    return vec4(0.0, 0.0, umbriel_clamped_progress, 1.0);
}
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout]
mode = "master"

[effects.preset.windows_in_open_marker]
kind = "animation"
shader = "open-marker.glsl"
[animation.windows_in]
enabled = true
duration_ms = 1600
curve = "linear"
style = "none"
effect = "windows_in_open_marker"

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = true
duration_ms = 600
curve = "linear"

[animation.windows_resize]
enabled = true
duration_ms = 600
curve = "linear"

[[window_rule]]
match.title = "^tiled-maximized-opener$"
default_maximize = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Every client follows its tile. A reflow is held until each resized client has redrawn, and on the frozen clock the
# motion then starts at the current instant, so spawn returns once the new window has redrawn away from its mapped
# width and await_redrawn waits the same way for a resized neighbour.
await_redrawn() {
  local title=$1 old_width=$2
  for _ in $(seq 80); do
    window=$(window_by_title "$title") && (($(jq .w <<< "$window") != old_width)) && return 0
    sleep 0.025
  done
  echo "$title never redrew away from width $old_width"
  return 1
}

spawn() {
  local title=$1 color=$2
  FOLLOW_CONFIGURES=1 FILL_COLOR="$color" "$UMBRIEL_UNMAP_CLIENT" "$title" 1200 700 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_redrawn "$title" 1200
}

survivor_width() { window_by_title tiled-open-survivor | jq .w; }

# Only the survivor is red. Its pixel count on a middle row directly observes its presented width without relying on
# IPC target geometry or the opening window's opacity.
red_width() {
  grim "$IMAGE"
  local pixels
  pixels=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.8 && g < 0.1 && b < 0.1' 1280x8+0+356)
  echo $(((pixels + 4) / 8))
}

blue_at() {
  local x=$1 y=$2
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "8x8+$((x - 4))+$((y - 4))" | awk '{ print $3 }'
}

# Animation time only moves by clock-advance: samples land at 300 ms (mid-reflow) and 900 ms (reflow done, windows_in
# at 0.56), and advancing 1600 ms finishes every timeline.
"$UMBRIEL" clock-freeze
spawn tiled-open-survivor 0xFFFF0000
"$UMBRIEL" clock-advance 1600
"$UMBRIEL" settle
before=$(red_width)
survivor_w=$(survivor_width)

spawn tiled-opener 0xFF0000FF
opener=$window
await_redrawn tiled-open-survivor "$survivor_w"
# IPC has the final layout origin but may still expose the committed client size. Master places this opener against
# the output's right edge, so derive a point well inside its final slot from that edge.
opener_x=$(jq -r '.x + ((1280 - .x) / 2 | floor)' <<< "$opener")
opener_y=$(jq -r '.y + (((720 - .y) * 7 / 8) | floor)' <<< "$opener")
"$UMBRIEL" clock-advance 300
early=$(red_width)
early_blue=$(blue_at "$opener_x" "$opener_y")

"$UMBRIEL" clock-advance 600
mid=$(red_width)
mid_blue=$(blue_at "$opener_x" "$opener_y")

"$UMBRIEL" clock-advance 1600
"$UMBRIEL" settle
final=$(red_width)
final_blue=$(blue_at "$opener_x" "$opener_y")

if ((before - final < 300)); then
  echo "opening a second tile did not produce a measurable reflow: before=$before final=$final"
  exit 1
fi
if ((early <= final + 20 || early >= before - 20)); then
  echo "survivor was not mid-windows_move at 0.3 s: before=$before early=$early final=$final"
  exit 1
fi
if ! ((early_blue >= 15 && early_blue <= 110)); then
  echo "opener did not start windows_in alongside the neighbour reflow: $early_blue"
  exit 1
fi
if ((mid < final - 20 || mid > final + 20)); then
  echo "survivor had not settled on its own windows_move clock: mid=$mid final=$final"
  exit 1
fi
if ! ((mid_blue > early_blue + 40 && mid_blue <= 220 && final_blue > 220)); then
  echo "opener windows_in did not keep its own clock past the reflow: early=$early_blue mid=$mid_blue final=$final_blue"
  exit 1
fi

settled=$(red_width)
survivor_w=$(survivor_width)
spawn tiled-maximized-opener 0xFF00FF00
await_redrawn tiled-open-survivor "$survivor_w"
"$UMBRIEL" clock-advance 300
maximized_early=$(red_width)
"$UMBRIEL" clock-advance 1600
"$UMBRIEL" settle
maximized_final=$(red_width)

if ((settled - maximized_final < 200)); then
  echo "the maximized opener did not take width from the survivor: ${settled} -> ${maximized_final}"
  exit 1
fi
if ((maximized_early <= maximized_final + 20 || maximized_early >= settled - 20)); then
  echo "the survivor snapped instead of reflowing under the maximized opener: ${settled} -> ${maximized_early} -> ${maximized_final}"
  exit 1
fi

# Keep the built-in popin while two admissions overlap. The third tile resizes the second while the first is still
# crossfading its resize, so the new hold must capture its surface without the held-snapshot opacity mask.
{
  cat "$BASE_CONFIG"
  cat <<'EOF'
[layout]
mode = "dwindle"
[colors]
backdrop = "#000000FF"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[animation]
duration_ms = 1000
curve = "linear"
EOF
} > "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch 2 > /dev/null
"$UMBRIEL" clock-advance 1600 > /dev/null
"$UMBRIEL" settle

assert_survivor_opaque() {
  local phase=$1 red green blue
  grim "$IMAGE"
  read -r red green blue <<< "$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 100 100)"
  if ((red < 245 || green > 10 || blue > 10)); then
    echo "$phase: established window flickered to rgb=($red, $green, $blue)"
    exit 1
  fi
}

spawn rapid-survivor 0xFFFF0000
"$UMBRIEL" clock-advance 1600 > /dev/null
"$UMBRIEL" settle
rapid_width=$(window_by_title rapid-survivor | jq .w)
spawn rapid-second 0xFF00FF00
await_redrawn rapid-survivor "$rapid_width"
"$UMBRIEL" clock-advance 40 > /dev/null
assert_survivor_opaque "before the third opening"
rapid_height=$(window_by_title rapid-second | jq .h)
spawn rapid-third 0xFF0000FF
for _ in $(seq 80); do
  (($(window_by_title rapid-second | jq .h) != rapid_height)) && break
  sleep 0.025
done
if (($(window_by_title rapid-second | jq .h) == rapid_height)); then
  echo "the third opening never resized the second tile"
  exit 1
fi
assert_survivor_opaque "at the third opening"
for elapsed in 20 40 60; do
  "$UMBRIEL" clock-advance 20 > /dev/null
  assert_survivor_opaque "$elapsed ms after the third opening"
done

echo "tiled openers kept their lifecycle timing alongside reflow, and overlapping openings preserved the established window's opacity"
