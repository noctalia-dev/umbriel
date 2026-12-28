#!/usr/bin/env bash
# The shadow cast by an animated border follows the border beyond the effect's padding, not only inside it.
set -euo pipefail

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/border-shadow-follows.png"
cat > "$UMBRIEL_RUNTIME_DIR/blink.glsl" <<'GLSL'
// A solid red ring up to 10 px from the client, half a second on and half a second off.
vec4 border(vec2 uv) {
  bool on = umbriel_border_distance(uv) < 10.0 && fract(umbriel_time) < 0.5;
  return on ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0);
}
GLSL
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false
[appearance]
border_width = 2
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = true
softness = 40
offset_x = 0
offset_y = 0
[colors]
backdrop = "#000000FF"
shadow = "#00FF00FF"
[effects]
border = "blink"
[effects.preset.blink]
kind = "border"
shader = "blink.glsl"
padding = 12
[[window_rule]]
default_floating = true
default_position = { x = 200, y = 120, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" caster 300 200 > "$UMBRIEL_RUNTIME_DIR/caster.log" 2>&1 &
for _ in $(seq 80); do
  window=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "caster")')
  [[ -n $window ]] && break
  sleep 0.025
done
[[ -n $window ]]
read -r x y w h < <(jq -r '"\(.x) \(.y) \(.w) \(.h)"' <<< "$window")

# The shadow's green 16 px below the client, by whether the ring is painted 6 px below it.
on="" off=""
for _ in $(seq 60); do
  grim "$IMAGE"
  read -r red _ < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "2x2+$((x + w / 2))+$((y + h + 6))")
  read -r _ green _ < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "2x2+$((x + w / 2))+$((y + h + 16))")
  if ((red > 200)); then on=$green; else off=$green; fi
  [[ -n $on && -n $off ]] && break
  sleep 0.05
done
if [[ -z $on || -z $off ]]; then
  echo "the ring did not blink: on '$on', off '$off'"
  exit 1
fi
if ((on < off + 10)); then
  echo "the shadow outside the padding did not follow the ring: $on with it, $off without"
  exit 1
fi
echo "the shadow outside the padding followed the ring: $on with it, $off without"
