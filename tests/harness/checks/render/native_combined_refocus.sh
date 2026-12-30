#!/usr/bin/env bash
# Focus/overview transitions between opaque and translucent title bars, live blur.
set -euo pipefail
source_path="$UMBRIEL_REPO/tests/harness/checks/render/title_bar_blur_refocus.sh"
sed -e '/^\[appearance.blur\]$/a include_title_bar = true' -e 's/^optimized = true$/optimized = false/' \
  "$source_path" > "$UMBRIEL_RUNTIME_DIR/combined-refocus.sh"
source "$UMBRIEL_RUNTIME_DIR/combined-refocus.sh"
