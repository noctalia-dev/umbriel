#!/usr/bin/env bash
# Keep the fused native composite equivalent to the stored reference through fades and colour controls.
set -euo pipefail
source_path="$UMBRIEL_REPO/tests/harness/checks/render/blur_composite.sh"
sed -e '/^\[appearance.blur\]$/a include_title_bar = true' \
  -e '/^\[animation\]$/i [appearance.title_bar]\nmode = "forced"\nheight = 40\n[colors.title_bar]\nbackground = "#0000000D"\nbackground_unfocused = "#0000000D"\n' \
  "$source_path" > "$UMBRIEL_RUNTIME_DIR/combined-composite.sh"
source "$UMBRIEL_RUNTIME_DIR/combined-composite.sh"
