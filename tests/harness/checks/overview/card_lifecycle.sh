#!/usr/bin/env bash
# A card admitted while the overview is open follows the same reveal as a normal-mode opener: fading in on windows_in
# while the neighbour reflows on windows_move once it has redrawn at its new size. Closing a card during tiled reflow
# must discard the copied windows_move effect before windows_out runs. The move shader paints the live blue card red.
# The close shader then paints its snapshot green only when it samples the original blue client, or magenta when the
# stale move shader is still composed into the snapshot. Only rules enable closing, with a shader for the first
# card and a centred popin for the second.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly FIRST_LOG="$UMBRIEL_RUNTIME_DIR/overview-close-first.log"
readonly SECOND_LOG="$UMBRIEL_RUNTIME_DIR/overview-close-second.log"
readonly MOVING="$UMBRIEL_RUNTIME_DIR/overview-close-moving.png"
readonly DURING="$UMBRIEL_RUNTIME_DIR/overview-close-during.png"
readonly OPENED="$UMBRIEL_RUNTIME_DIR/overview-close-opened.png"
readonly AFTER="$UMBRIEL_RUNTIME_DIR/overview-close-after.png"

cat > "$UMBRIEL_RUNTIME_DIR/overview-move.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/overview-close.glsl" <<'GLSL'
vec4 animation(vec2 uv) {
    vec4 source = umbriel_sample(uv);
    return source.b > 0.5 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0);
}
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "master"

[animation]
curve = "linear"

[animation.windows_in]
enabled = true
duration_ms = 600
style = "fade"

[effects.preset.windows_out_overview_close]
kind = "animation"
shader = "overview-close.glsl"
[animation.windows_out]
enabled = false

[[window_rule]]
match.title = "^overview-close-first$"
animation.windows_out.enabled = true
animation.windows_out.duration_ms = 1000
animation.windows_out.effect = "windows_out_overview_close"

[[window_rule]]
match.title = "^overview-close-second$"
animation.windows_out.enabled = true
animation.windows_out.duration_ms = 1000
animation.windows_out.curve = "linear"
animation.windows_out.style = "popin"
animation.windows_out.scale = 0.2

[effects.preset.windows_move_overview_move]
kind = "animation"
shader = "overview-move.glsl"
[animation.windows_move]
enabled = true
duration_ms = 1600
effect = "windows_move_overview_move"

[colors]
backdrop = "#000000FF"

[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[overview]
zoom = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

color_pixels() {
  local image=$1 expression=$2
  "$UMBRIEL_PIXEL_PROBE" "$image" count "$expression"
}

# Every client follows its tile. A reflow is held until each resized client has redrawn, and on the frozen clock the
# motion then starts at the current instant, so wait for a window's committed width to leave its old value.
await_redrawn() {
  local title=$1 old_width=$2
  for _ in $(seq 80); do
    window=$(window_by_title "$title") && (($(jq .w <<< "$window") != old_width)) && return 0
    sleep 0.025
  done
  echo "$title never redrew away from width $old_width"
  return 1
}

FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" overview-close-first 1200 700 > "$FIRST_LOG" 2>&1 &
await_redrawn overview-close-first 1200
first_id=$(jq -r .id <<< "$window")
first_w=$(jq .w <<< "$window")
"$UMBRIEL" settle

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

# Animation time only moves by clock-advance from here: samples land 120 ms and 720 ms into the admission, and 120 ms
# into the close. Advancing 1600 ms finishes every timeline, including the reflow each change starts.
"$UMBRIEL" clock-freeze

# Mapping the second tile starts a long windows_move transition on the established first tile and its overview card
# once both clients have redrawn at their slots.
FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF00FFFF "$UMBRIEL_UNMAP_CLIENT" overview-close-second 1200 700 > "$SECOND_LOG" 2>&1 &
await_redrawn overview-close-second 1200
await_redrawn overview-close-first "$first_w"
"$UMBRIEL" clock-advance 120
grim "$MOVING"
moving_red=$(color_pixels "$MOVING" 'r > 0.8 && g < 0.1 && b < 0.1')
if ((moving_red < 4000)); then
  echo "setup did not put the first overview card under windows_move: red_pixels=$moving_red"
  exit 1
fi

# The opener fades in alongside the reflow its admission caused, exactly as it would outside the overview. Only the
# opener carries green and blue, so a partial value counts it whether it is over the red card or the black backdrop.
opening_dim=$(color_pixels "$MOVING" 'g > 0.08 && g < 0.7 && b > 0.08 && b < 0.7')
if ((opening_dim < 4000)); then
  echo "the overview opener did not fade in alongside the neighbour reflow: dim=$opening_dim"
  exit 1
fi

# windows_in ends 600 ms after the admission, while windows_move still runs until 1600 ms.
"$UMBRIEL" clock-advance 600
grim "$OPENED"
opened_cyan=$(color_pixels "$OPENED" 'g > 0.8 && b > 0.8 && r < 0.1')
if ((opened_cyan < 4000)); then
  echo "the overview opener never finished its windows_in: opaque=$opened_cyan"
  exit 1
fi
opened_red=$(color_pixels "$OPENED" 'r > 0.8 && g < 0.1 && b < 0.1')
if ((opened_red < 4000)); then
  echo "the overview opener's windows_in did not finish ahead of the neighbour reflow: red_pixels=$opened_red"
  exit 1
fi
"$UMBRIEL" clock-advance 1600
"$UMBRIEL" settle

"$UMBRIEL" msg window-close "$first_id" > /dev/null
await_window_closed overview-close-first
"$UMBRIEL" clock-advance 120
grim "$DURING"
during_green=$(color_pixels "$DURING" 'g > 0.8 && r < 0.1 && b < 0.1')
during_magenta=$(color_pixels "$DURING" 'r > 0.8 && g < 0.1 && b > 0.8')
if ((during_green < 4000)); then
  echo "overview card did not run windows_out from its original client buffer: green=$during_green magenta=$during_magenta"
  exit 1
fi
if ((during_magenta > 40)); then
  echo "overview close snapshot retained its stale windows_move shader: green=$during_green magenta=$during_magenta"
  exit 1
fi

"$UMBRIEL" clock-advance 1600
"$UMBRIEL" settle
grim "$AFTER"
after_green=$(color_pixels "$AFTER" 'g > 0.8 && r < 0.1 && b < 0.1')
after_magenta=$(color_pixels "$AFTER" 'r > 0.8 && g < 0.1 && b > 0.8')
if ((after_green > 40 || after_magenta > 40)); then
  echo "overview close snapshot remained after windows_out: green=$after_green magenta=$after_magenta"
  exit 1
fi

# Halfway to a scale of 0.2 the second card should cover 60% of its original width, around the same centre.
read -r x _ width _ < <("$UMBRIEL_PIXEL_PROBE" "$AFTER" bbox 'g > 0.8 && b > 0.8 && r < 0.1')
second_id=$(window_by_title overview-close-second | jq -r .id)
"$UMBRIEL" msg window-close "$second_id" > /dev/null
await_window_closed overview-close-second
"$UMBRIEL" clock-advance 500
grim "$DURING"
read -r mid_x _ mid_width _ < <("$UMBRIEL_PIXEL_PROBE" "$DURING" bbox 'g > 0.2 && b > 0.2 && r < 0.1')
if ((width < 100 || mid_width < width * 58 / 100 || mid_width > width * 62 / 100 ||
     mid_x < x + width * 18 / 100 || mid_x > x + width * 22 / 100)); then
  echo "overview close ignored the popin rule: x=$x width=$width mid_x=$mid_x mid_width=$mid_width"
  exit 1
fi

echo "overview admission followed reflow, then closing cards used their own shader and popin rules"
