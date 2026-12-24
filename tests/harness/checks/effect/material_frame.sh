#!/usr/bin/env bash
# Reuse the shared-frame/alpha fixture with glass, window and overlay chains.
set -euo pipefail
cat > "$UMBRIEL_RUNTIME_DIR/invert.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return umbriel_sample(uv).bgra; }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/finish.glsl" <<'GLSL'
vec4 window(vec2 uv) { vec4 c = umbriel_sample(uv).bgra; return c + vec4(0, 0, 0.1 * c.a, 0); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/identity.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/overlay.glsl" <<'GLSL'
vec4 window(vec2 uv) { vec4 c = umbriel_sample(uv); return c - vec4(0, 0, 0.1 * c.a, 0); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/ring.glsl" <<'GLSL'
vec4 border(vec2 uv) { return vec4(0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[effects.preset.finish]
kind = "window"
passes = [{shader="finish.glsl"}, {shader="identity.glsl"}]
[effects.preset.ring]
kind = "border"
shader = "ring.glsl"
overlay = "overlay"
[effects.preset.overlay]
kind = "window"
passes = [{shader="identity.glsl"}, {shader="overlay.glsl"}]
[[window_rule]]
match.title = "^glass-frame$"
window_effect = "finish"
border_effect = "ring"
CONFIG
# shellcheck source=tests/harness/checks/effect/glass_frame.sh
source "$UMBRIEL_REPO/tests/harness/checks/effect/glass_frame.sh" 2 'passes = [{shader="frame.glsl"}, {shader="invert.glsl"}]'
echo 'glass, window and border-overlay chains share the attached frame below content'
# A time reader only in the second window pass must schedule frames.
cat > "$UMBRIEL_RUNTIME_DIR/identity.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv) + vec4(0.01 * sin(umbriel_time), 0, 0, 0); }
GLSL
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add > 0' > /dev/null
# No partially compiled chain survives a bad tail. Repair both users of the file.
echo 'invalid shader' > "$UMBRIEL_RUNTIME_DIR/identity.glsl"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" effects --json | jq -e '[.presets[] | select(.name == "finish" or .name == "overlay") | .state] == ["failed", "failed"]' > /dev/null
cat > "$UMBRIEL_RUNTIME_DIR/identity.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv); }
GLSL
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" effects --json | jq -e '[.presets[] | select(.name == "finish" or .name == "overlay") | .state] == ["compiled", "compiled"]' > /dev/null
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
# Native blur feeds the same runner; raw and blurred inputs stay independent.
sed -i '/^\[appearance.blur\]$/,+1d' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[appearance.blur]
enabled = true
include_title_bar = true
noise = 0.0
brightness = 0.875
contrast = 1.0
saturation = 1.0
[[window_rule]]
match.title = "^glass-frame$"
backdrop_effect = "off"
blur = true
blur_optimized = false
CONFIG
cat > "$UMBRIEL_RUNTIME_DIR/finish.glsl" <<'GLSL'
vec4 window(vec2 uv) { return vec4(uv.y, umbriel_sample_backdrop(uv).g, umbriel_sample_blurred(uv).g, 1); }
GLSL
cp "$UMBRIEL_RUNTIME_DIR/identity.glsl" "$UMBRIEL_RUNTIME_DIR/overlay.glsl"
"$UMBRIEL" msg config-reload > /dev/null
capture
read -r tr tg tb < <(sample "$((x+w/2))" "$((y-4))")
read -r cr cg cb < <(sample "$((x+w/2))" "$((y+3))")
((tr > 20 && tr < 35 && cr > 25 && cr < 40 && cr-tr < 10 && tg > 57 && tg < 65 && cg > 57 && cg < 65 && tb > 27 && tb < 35 && cb > 27 && cb < 35)) || {
  echo "native material inputs/frame: title=$tr,$tg,$tb client=$cr,$cg,$cb"; exit 1;
}
echo 'tail-only scheduling, atomic failure/repair and native blur material inputs verified'
# Disabling the native kernel must not disable the independent window material.
cat > "$UMBRIEL_RUNTIME_DIR/finish.glsl" <<'GLSL'
vec4 window(vec2 uv) { return vec4(1, 0, 0, 1); }
GLSL
cp "$UMBRIEL_CONFIG" "$UMBRIEL_RUNTIME_DIR/native-material.toml"
for setting in 'radius = 0' 'passes = 0'; do
  cp "$UMBRIEL_RUNTIME_DIR/native-material.toml" "$UMBRIEL_CONFIG"
  sed -i "/^\\[appearance.blur\\]/a $setting" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  capture
  read -r r g b < <(sample "$((x+w/2))" "$((y+10))")
  ((r > 235 && g < 5 && b < 5)) || { echo "window material lost with $setting: $r,$g,$b"; exit 1; }
done
echo 'window materials survive a disabled native blur kernel'
