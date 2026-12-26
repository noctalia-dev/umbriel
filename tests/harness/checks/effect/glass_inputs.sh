#!/usr/bin/env bash
# Run the backdrop lifecycle fixture through the preblurred input.
# A small, nonzero blurred contribution retains the lifecycle fixture's colour assertions.
set -euo pipefail
source_path="$UMBRIEL_REPO/tests/harness/checks/effect/backdrop.sh"
sed -e 's/umbriel_sample(uv)/mix(umbriel_sample(uv), umbriel_sample_blurred(uv), 0.001)/g' \
    -e '/^shader = "backdrop.glsl"$/a [effects.preset.glass.backdrop_input]\nblur_radius = 5\nblur_passes = 3\npadding = 16\ninclude_title_bar = true' \
    "$source_path" > "$UMBRIEL_RUNTIME_DIR/glass-lifecycle.sh"
source "$UMBRIEL_RUNTIME_DIR/glass-lifecycle.sh"
