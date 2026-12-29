#!/usr/bin/env bash
# A backdrop shader leaves the window's shadow alone: a translucent window casts the same shadow with one as without.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/shadow.png"
cat > "$UMBRIEL_RUNTIME_DIR/backdrop.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return umbriel_sample(uv); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false
[appearance]
border_width = 0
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
[effects.preset.glass]
kind = "backdrop"
shader = "backdrop.glsl"
[[window_rule]]
match.title = "^shadow-"
default_floating = true
[[window_rule]]
match.title = "^shadow-plain$"
default_position = { x = 100, y = 100, anchor = "top_left" }
[[window_rule]]
match.title = "^shadow-glass$"
default_position = { x = 600, y = 100, anchor = "top_left" }
backdrop_effect = "glass"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
for title in shadow-plain shadow-glass; do
  FILL_COLOR=0x40400000 "$UMBRIEL_UNMAP_CLIENT" "$title" 300 200 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_lines "$UMBRIEL_RUNTIME_DIR/$title.log" mapped 1
done
"$UMBRIEL" settle > /dev/null
grim "$IMAGE"

# The green just below the middle of a window's bottom edge, where only its shadow draws.
shadow_below() {
  local x y w h
  read -r x y w h < <(window_by_title "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$((x + w / 2))" "$((y + h + 2))" | cut -d' ' -f2
}
plain=$(shadow_below shadow-plain)
glass=$(shadow_below shadow-glass)
if ((plain < 60)); then
  echo "the plain window casts no shadow to compare with: $plain"
  exit 1
fi
if ((glass < plain - 2 || glass > plain + 2)); then
  echo "a backdrop shader changed the window's shadow: $glass, without one $plain"
  exit 1
fi
echo "shadow $glass with a backdrop shader, $plain without"
