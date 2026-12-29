#!/usr/bin/env bash
# Leaving maximize, fullscreen or maximize-to-edges puts the strip back where it rested before, whether a focus move,
# a manual scroll or a resize left it there. A window that leaves a maximized column also leaves the maximized state.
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
  local context=$1 before after toggle
  shift
  before=$(strip)
  for toggle in "$@"; do
    act "window-toggle-$toggle"
  done
  after=$(strip)
  [[ $after == "$before" ]] || { echo "$context: $* moved the strip from '$before' to '$after'"; exit 1; }
}

expect_round_trips() {
  local toggle
  for toggle in maximize fullscreen maximize-to-edges; do
    expect_restored "$1" "$toggle" "$toggle"
  done
}

act column-focus-first
act window-focus-right
expect_round_trips "reached from the left"
act layout-scroll-left
expect_round_trips "scrolled by hand"

act column-center
expect_restored "centered by hand" maximize-to-edges fullscreen fullscreen maximize-to-edges

# Resizing out of full width bypasses the toggle, so the rest it recorded must not outlive it.
act window-toggle-maximize
act window-modify-width-right -0.5
act window-focus-right
act window-focus-left
expect_round_trips "resized out of full width"

expect_maximized() {
  local actual
  actual=$("$UMBRIEL" windows --json | jq -r --arg title "$1" '.[] | select(.title == $title) | .maximized')
  [[ $actual == "$2" ]] || { echo "$3: expected $1 maximized=$2, got $actual"; exit 1; }
}

# strip-a joins strip-b's column, which is then maximized through it.
act column-focus-first
act window-move-right
act window-toggle-maximize
expect_maximized strip-a true "maximized in a shared column"
act window-move-right
expect_maximized strip-a false "moved out of the maximized column"

# Trading places leaves the full width with the column, not the window.
act window-toggle-maximize
expect_maximized strip-a true "maximized in its own column"
act window-swap-right
expect_maximized strip-a false "swapped out of the maximized column"
