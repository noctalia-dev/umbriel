#!/usr/bin/env bash
# Exercise the established SSD blur contract with the opt-in combined path.
set -euo pipefail
source_path="$UMBRIEL_REPO/tests/harness/checks/render/title_bar_blur.sh"
sed '/^\[appearance.blur\]$/a include_title_bar = true' "$source_path" > "$UMBRIEL_RUNTIME_DIR/combined-title.sh"
source "$UMBRIEL_RUNTIME_DIR/combined-title.sh"
