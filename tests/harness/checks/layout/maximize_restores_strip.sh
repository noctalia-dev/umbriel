#!/usr/bin/env bash
# Leaving maximize, fullscreen or maximize-to-edges puts the strip back where it rested before, whether a focus move,
# a manual scroll or a resize left it there.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"

[animation]
duration_ms = 1
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for title in strip-a strip-b strip-c; do
  foot --title="$title" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$title"
done

act() {
  "$UMBRIEL" msg "$@" > /dev/null
  "$UMBRIEL" settle
}

strip() { "$UMBRIEL" windows --json | jq -r 'sort_by(.title) | map(.x) | join(" ")'; }

expect_restored() {
  local before after
  before=$(strip)
  for toggle in window-toggle-maximize window-toggle-fullscreen window-toggle-maximize-to-edges; do
    act "$toggle"
    act "$toggle"
    after=$(strip)
    [[ $after == "$before" ]] || { echo "$1: $toggle twice moved the strip from '$before' to '$after'"; exit 1; }
  done
}

act column-focus-first
act window-focus-right
expect_restored "reached from the left"
act layout-scroll-left
expect_restored "scrolled by hand"

# Resizing out of full width bypasses the toggle, so the rest it recorded must not outlive it.
act window-toggle-maximize
act window-modify-width-right -0.5
act window-focus-right
act window-focus-left
expect_restored "resized out of full width"
