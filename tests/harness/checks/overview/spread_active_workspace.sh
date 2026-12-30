#!/usr/bin/env bash
# With all_workspaces = false the spread's grid follows the active workspace: switching workspaces and moving windows
# under the open spread arrange it again.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/grid.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF2'

[output."HEADLESS-1"]
workspaces = 2

[overview]
background_blur = false
shortcuts = false

[overview.spread]
all_workspaces = false
workspace_strip = false

[animation]
enabled = false
EOF2
"$UMBRIEL" msg config-reload > /dev/null

expect_grid() {
  "$UMBRIEL" settle
  grim "$IMAGE"
  local green
  green=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g > 0.8 && r < 0.1 && b < 0.1')
  case $1 in
    window) ((green > 1000)) && return ;;
    empty) ((green == 0)) && return ;;
  esac
  echo "$2: expected the grid to show $1, got $green green pixels: $("$UMBRIEL" windows --json)"
  exit 1
}

FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" member 1200 700 > "$UMBRIEL_RUNTIME_DIR/member.log" 2>&1 &
await_window member
"$UMBRIEL" settle

"$UMBRIEL" msg overview-open spread > /dev/null
expect_grid window "opening on the window's workspace"
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
expect_grid empty "switching to the empty workspace"
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
expect_grid window "switching back"
"$UMBRIEL" msg window-move-to-workspace-silent --index 2 > /dev/null
expect_grid empty "moving the window away"
