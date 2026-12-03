#!/usr/bin/env bash
# harness: outputs=1
# Reloading a window rule that restyles a window's open animation prepares the matching program: after a reload
# changes the target's open style from the global slide to fade, the target fades in. Regression: a reload that only
# changes a rule's animation style or enablement must re-prepare the effect registry.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/style-reload.png"
readonly DURATION_MS=5000

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[animation]
duration_ms = 5000
curve = "linear"

[animation.windows_in]
style = "slide"

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = false

[animation.dim_unfocused]
enabled = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

# The global slide needs no fade program. A later reload adds the rule that restyles the target as a fade, so that
# reload must prepare the fade program.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.title = "^reload-target$"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 180, anchor = "top_left" }
animation.windows_in.style = "fade"
EOF
"$UMBRIEL" msg config-reload > /dev/null

spawn() {
  FILL_COLOR=0xFF0000FF "$CLIENT" "$1" 400 240 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  for _ in $(seq 80); do
    if "$UMBRIEL" windows --json | jq -e --arg title "$1" 'any(.[]; .title == $title)' > /dev/null; then
      return 0
    fi
    sleep 0.025
  done
  echo "timed out waiting for $1" >&2
  return 1
}

sample_blue() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" mean "40x40+$1+$2" | awk '{ print $3 }'
}

# Animation time only moves by clock-advance: 2500 ms is half the 5000 ms timeline, so a prepared fade is partway.
"$UMBRIEL" clock-freeze
spawn reload-target
"$UMBRIEL" clock-advance "$((DURATION_MS / 2))"
target=$(sample_blue 280 280)

if ! ((target >= 90 && target <= 165)); then
  echo "rule restyle reload did not prepare the fade program: blue=$target"
  exit 1
fi

echo "reloading a rule that restyles a window's open animation prepared the fade program"
