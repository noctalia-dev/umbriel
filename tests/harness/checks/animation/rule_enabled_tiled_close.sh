#!/usr/bin/env bash
# harness: outputs=1
# A window rule can enable a window's close animation while that event is disabled globally, and closing a tiled window
# must then run the animation instead of holding its last frame. Regression: the held-versus-animated decision must
# follow the resolved per-window close state, and the held list must only take snapshots that were captured held.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-tiled-close.png"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/rule-close-tile.log"

cat > "${UMBRIEL_CONFIG%/*}/rule_close_green.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }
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

[animation]
enabled = true
duration_ms = 1600
curve = "linear"

[animation.windows_in]
enabled = false

[animation.windows_move]
enabled = true
duration_ms = 150
curve = "linear"

[animation.windows_out]
enabled = false
duration_ms = 1600
curve = "linear"
style = "fade"
effect = "rule_close_green"

[effects.preset.rule_close_green]
kind = "animation"
shader = "rule_close_green.glsl"

[[window_rule]]
match.title = "^rule-close-tile$"
animation.windows_out.enabled = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Red content, so a close that animates through the green effect and one that holds the last frame are both
# unmistakable against the black backdrop.
FILL_COLOR=0xFFFF0000 "$CLIENT" rule-close-tile 800 500 > "$CLIENT_LOG" 2>&1 &
window=
for _ in $(seq 80); do
  window=$("$UMBRIEL" windows --json | jq -c '.[] | select(.title == "rule-close-tile")')
  [[ -n $window ]] && break
  sleep 0.025
done
if [[ -z $window ]]; then
  echo "rule-enabled close client did not map"
  exit 1
fi
if [[ $(jq -r '.floating' <<< "$window") != false ]]; then
  echo "rule-enabled close client did not tile: $window"
  exit 1
fi

sample_x=$(jq -r '.x + (.w / 2 | floor)' <<< "$window")
sample_y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
window_id=$(jq -r .id <<< "$window")

# Animation time only moves by clock-advance; the 2000 ms advance later finishes the 1600 ms windows_out timeline.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-close "$window_id" > /dev/null
for _ in $(seq 80); do
  grep -q '^unmapped$' "$CLIENT_LOG" && break
  sleep 0.025
done
if ! grep -q '^unmapped$' "$CLIENT_LOG"; then
  echo "rule-enabled close client did not unmap"
  exit 1
fi
for _ in $(seq 80); do
  if ! "$UMBRIEL" windows --json | jq -e 'any(.[]; .title == "rule-close-tile")' > /dev/null; then
    break
  fi
  sleep 0.025
done

sample() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "8x8+${sample_x}+${sample_y}"
}

# The 150 ms windows_move timeline ended long ago while the rule-enabled windows_out timeline is near its start. A
# snapshot captured held would have gone with the reflow by now, leaving the backdrop.
"$UMBRIEL" clock-advance 350
read -r red green blue < <(sample)
if ! ((green > 220 && red < 30 && blue < 30)); then
  echo "a rule-enabled tiled close did not animate its own windows_out: sampled $red $green $blue"
  exit 1
fi

"$UMBRIEL" clock-advance 2000
"$UMBRIEL" settle
read -r red green blue < <(sample)
if ! ((green < 30 && red < 30 && blue < 30)); then
  echo "rule-enabled tiled close snapshot remained after windows_out: sampled $red $green $blue"
  exit 1
fi

echo "a window rule enabled a globally disabled close animation and its tiled close ran that animation"
