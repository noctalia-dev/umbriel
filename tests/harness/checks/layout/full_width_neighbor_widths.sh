#!/usr/bin/env bash
# Toggling one column to full width leaves the widths of the columns after it alone, even when fractional widths round
# differently at a new strip position.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.4
EOF
"$UMBRIEL" msg config-reload > /dev/null

for title in slot-a slot-b slot-c slot-d slot-e; do
  foot --title="$title" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$title"
done

act() {
  "$UMBRIEL" msg "$@" > /dev/null
  "$UMBRIEL" settle
}

neighbor_widths() {
  "$UMBRIEL" windows --json | jq -r '[.[] | select(.title != "slot-a")] | sort_by(.title) | map(.w) | join(" ")'
}

act window-focus "$(window_by_title slot-a | jq -r '.id')"
before=$(neighbor_widths)
for state in maximized restored; do
  act window-toggle-maximize
  after=$(neighbor_widths)
  [[ $after == "$before" ]] || { echo "$state: neighbor widths went from '$before' to '$after'"; exit 1; }
done
