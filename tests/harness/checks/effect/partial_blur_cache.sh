#!/usr/bin/env bash
set -euo pipefail
cat > "$UMBRIEL_RUNTIME_DIR/partial-screen.glsl" <<'GLSL'
vec4 screen(vec2 uv) { return vec4(umbriel_sample(uv).rgb * 0.8, 1.0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[effects]
screen = "partial-screen"
in_capture = true
[effects.preset.partial-screen]
kind = "screen"
shader = "partial-screen.glsl"
CONFIG
source "$UMBRIEL_REPO/tests/harness/checks/render/partial_blur_cache.sh"
