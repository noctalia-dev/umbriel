#!/usr/bin/env bash
# A window forgets a maximize to edges when it unmaps, also one that fullscreen covers. The remapped window is still
# fullscreen, and leaving that puts it in its tile.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOC'
[animation]
enabled = false
EOC
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec {control}<> "$UMBRIEL_RUNTIME_DIR/control"
REMAP_ON_STDIN=1 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" remapped <&"$control" \
  > "$UMBRIEL_RUNTIME_DIR/remapped.log" 2>&1 &

expect_state() {
  "$UMBRIEL" settle
  window_by_title remapped | jq -e --argjson edges "$1" --argjson fullscreen "$2" \
    '.maximized_to_edges == $edges and .fullscreen == $fullscreen' > /dev/null || {
    echo "$3: $(window_by_title remapped)"
    exit 1
  }
}

await_window remapped
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
expect_state true false "maximized to edges"
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect_state false true "fullscreen from edges"

"$UMBRIEL" msg window-close > /dev/null
await_window_closed remapped
printf r >&"$control"
await_window remapped
expect_state false true "remapped"
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect_state false false "left fullscreen after the remap"
