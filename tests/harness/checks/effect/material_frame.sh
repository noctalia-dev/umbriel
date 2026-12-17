#!/usr/bin/env bash
# Reuse the shared-frame/alpha fixture with glass, window and overlay chains.
set -euo pipefail
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)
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
python3 - "$repo" "$UMBRIEL_RUNTIME_DIR/material-frame.sh" <<'PY'
from pathlib import Path
import sys
repo, destination = sys.argv[1:]
source = (Path(repo) / 'tests/harness/checks/effect/glass_frame.sh').read_text()
source = source.replace('repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)', 'repo=' + repr(repo))
source = source.replace('border_width = 0', 'border_width = 2')
source = source.replace('[effects]\n', '[effects]\nwindow = "finish"\nborder = "ring"\n')
source = source.replace('shader = "frame.glsl"', 'passes = [{shader="frame.glsl"}, {shader="invert.glsl"}]')
source = source.replace('[[window_rule]]', '''[effects.preset.finish]
kind = "window"
passes = [{shader="finish.glsl"}, {shader="identity.glsl"}]
[effects.preset.ring]
kind = "border"
shader = "ring.glsl"
overlay = "overlay"
[effects.preset.overlay]
kind = "window"
passes = [{shader="identity.glsl"}, {shader="overlay.glsl"}]
[[window_rule]]''', 1)
source = source.replace('&& tb > 92 && cb > 92', '&& tb > 92 && cb > 92 && tb < 103 && cb < 103')
Path(destination).write_text(source)
PY
# The generated fixture defines capture/sample and assigns x, y and w.
# shellcheck source=tests/harness/checks/effect/glass_frame.sh
source "$UMBRIEL_RUNTIME_DIR/material-frame.sh"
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
python3 - "$UMBRIEL_CONFIG" <<'PY'
from pathlib import Path
import sys
path = Path(sys.argv[1])
s = path.read_text().replace('backdrop_effect = "glass"', 'backdrop_effect = "off"\nblur = true\nblur_optimized = false')
s = s.replace('[appearance.blur]\nenabled = false', '''[appearance.blur]
enabled = true
include_title_bar = true
noise = 0.0
brightness = 0.875
contrast = 1.0
saturation = 1.0''')
path.write_text(s)
PY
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
