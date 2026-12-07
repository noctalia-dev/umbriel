#!/usr/bin/env bash
# harness: outputs=1
# A rule can select the dimming animation shader for one window while the dim amount is zero and no global dimming
# shader is configured, and a focus change must still run that shader. Regression: the decision to start a focus
# transition must use the resolved per-window shader selection, not only the global one.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/rule-enabled-dim-effect.png"
readonly DURATION_MS=4000

cat > "${UMBRIEL_CONFIG%/*}/dim_rule_red.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }
GLSL

cat >> "$UMBRIEL_CONFIG" <<'EOF'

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

[animation]
enabled = true
duration_ms = 4000
curve = "linear"

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.border]
enabled = false

[animation.dim_unfocused]
enabled = true
duration_ms = 4000
curve = "linear"
dim = 0.0

[effects.preset.dim_rule_red]
kind = "animation"
shader = "dim_rule_red.glsl"

[[window_rule]]
match.title = "^dim-rule-target$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 120, y = 200, anchor = "top_left" }
animation.dim_unfocused.effect = "dim_rule_red"

[[window_rule]]
match.title = "^dim-rule-peer$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 700, y = 200, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Green content, so a rule-selected red shader that runs and one that never starts are unmistakable.
FILL_COLOR=0xFF00FF00 "$CLIENT" dim-rule-target 300 200 > "$UMBRIEL_RUNTIME_DIR/dim-rule-target.log" 2>&1 &
FILL_COLOR=0xFF00FF00 "$CLIENT" dim-rule-peer 300 200 > "$UMBRIEL_RUNTIME_DIR/dim-rule-peer.log" 2>&1 &
for _ in $(seq 80); do
  if "$UMBRIEL" windows --json | jq -e 'any(.[]; .title == "dim-rule-peer")' > /dev/null; then
    break
  fi
  sleep 0.025
done

windows=$("$UMBRIEL" windows --json)
target=$(jq -c '.[] | select(.title == "dim-rule-target")' <<< "$windows")
peer=$(jq -c '.[] | select(.title == "dim-rule-peer")' <<< "$windows")
if [[ -z $target || -z $peer ]]; then
  echo "dim rule clients did not map"
  exit 1
fi
target_id=$(jq -r .id <<< "$target")
peer_id=$(jq -r .id <<< "$peer")
sample_x=$(jq -r '.x + (.w / 2 | floor) - 20' <<< "$target")
sample_y=$(jq -r '.y + (.h / 2 | floor) - 20' <<< "$target")

# Animation time only moves by clock-advance. Focus the target and let the forward transition finish, then move focus
# away: with a zero dim amount only the rule's shader can make the focus change visible.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus "$target_id" > /dev/null
"$UMBRIEL" clock-advance "$DURATION_MS"
"$UMBRIEL" msg window-focus "$peer_id" > /dev/null
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
grim "$IMAGE"
read -r red green blue < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x40+${sample_x}+${sample_y}")
if ! ((red > 200 && green < 40 && blue < 40)); then
  echo "a rule-selected dimming shader did not start a focus transition at dim = 0.0: rgb=$red $green $blue"
  exit 1
fi

echo "a rule-selected dimming shader started a focus transition with a zero dim amount and no global shader"
