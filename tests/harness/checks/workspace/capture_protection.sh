#!/usr/bin/env bash
# harness: outputs=2
# Workspace privacy follows live membership and positional changes, and cannot be overridden by a window rule.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-1]
workspaces = ["public", "private"]
[output.HEADLESS-2]
workspaces = ["destination"]
[[workspace]]
name = "destination"
order = -1
[[workspace]]
name = "private"
block_capture = true
[[window_rule]]
block_capture = false
[[workspace]]
index = 1
output = "HEADLESS-2"
block_capture = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch public > /dev/null
FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" moving-private 400 300 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window moving-private
id=$(window_by_title moving-private | jq -r .id)
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/privacy.png"
assert_visible() {
  "$UMBRIEL" settle > /dev/null
  grim "$IMAGE"
  local pixels
  pixels=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r>0.9&&b>0.9&&g<0.1')
  ((pixels > 1000)) || { echo 'public window missing from capture'; return 1; }
}
assert_hidden() {
  "$UMBRIEL" settle > /dev/null
  capture_assert_hidden "$IMAGE"
}
assert_visible
mkfifo "$UMBRIEL_RUNTIME_DIR/share-control"
exec 7<> "$UMBRIEL_RUNTIME_DIR/share-control"
CAPTURE_CONTROL=1 "$UMBRIEL_CAPTURE_CLIENT" --window "$id" <&7 > "$UMBRIEL_RUNTIME_DIR/share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/share.log" 'frame ' 1
# The destination protects position 1, but public is inserted at position 2. Its share must survive the transfer.
"$UMBRIEL" msg workspace-move-to-output HEADLESS-2 public > /dev/null
positions=$("$UMBRIEL" workspaces --json)
jq -e 'any(.[]; .name == "public" and .output == "HEADLESS-2" and .index == 2)' <<< "$positions" > /dev/null \
  || { echo "unexpected transferred position: $positions"; exit 1; }
"$UMBRIEL" settle > /dev/null
printf 'sync public-transfer\n' >&7
await_lines "$UMBRIEL_RUNTIME_DIR/share.log" 'synced public-transfer ' 1
if rg '^session-stopped |protocol.error' "$UMBRIEL_RUNTIME_DIR/share.log"; then exit 1; fi
"$UMBRIEL" msg workspace-move-to-output HEADLESS-1 public > /dev/null
"$UMBRIEL" msg window-move-to-workspace private > /dev/null
assert_hidden
await_lines "$UMBRIEL_RUNTIME_DIR/share.log" 'session-stopped ' 1
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/denied.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/denied.log" 'session-stopped ' 1
if rg '^frame |protocol error' "$UMBRIEL_RUNTIME_DIR/denied.log"; then exit 1; fi
"$UMBRIEL" msg overview-open > /dev/null
assert_hidden
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" msg window-move-to-workspace public > /dev/null
assert_visible
"$UMBRIEL" msg window-move-to-workspace private > /dev/null
assert_hidden
# Named privacy follows the workspace to another output.
"$UMBRIEL" msg workspace-move-to-output HEADLESS-2 private > /dev/null
assert_hidden
"$UMBRIEL" msg workspace-move-to-output HEADLESS-1 private > /dev/null
assert_hidden
# Only workspace policy changes on reload, not the window's rules or layout.
sed -i 's/block_capture = true/block_capture = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
assert_visible
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[[workspace]]
index = 2
output = "HEADLESS-1"
block_capture = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
assert_hidden
"$UMBRIEL" msg workspace-move-up > /dev/null
assert_visible
"$UMBRIEL" msg workspace-move-down > /dev/null
assert_hidden
"$UMBRIEL" msg workspace-move-to-output HEADLESS-2 private > /dev/null
assert_visible
"$UMBRIEL" msg workspace-move-to-output HEADLESS-1 private > /dev/null
assert_hidden
# Pinned windows follow the active workspace on their output.
"$UMBRIEL" msg window-toggle-pinned > /dev/null
"$UMBRIEL" msg workspace-switch public > /dev/null
assert_visible
"$UMBRIEL" msg workspace-switch private > /dev/null
assert_hidden
"$UMBRIEL" msg window-toggle-pinned > /dev/null
# A new window must be protected from its first captured frame too.
FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" born-private 300 200 > "$UMBRIEL_RUNTIME_DIR/born.log" 2>&1 &
await_window born-private
assert_hidden
TRANSIENT_SUITE=mapped-together FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" transient-child 200 150 > "$UMBRIEL_RUNTIME_DIR/transient.log" 2>&1 &
await_window transient-child
assert_hidden
# Detached workspaces retain output-qualified positional protection across reloads.
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/displaced.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/displaced.log" 'session-stopped ' 1
if rg '^frame |protocol.error' "$UMBRIEL_RUNTIME_DIR/displaced.log"; then exit 1; fi
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/detached-before-reload.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/detached-before-reload.log" 'session-stopped ' 1
if rg '^frame |protocol error' "$UMBRIEL_RUNTIME_DIR/detached-before-reload.log"; then exit 1; fi
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
gap = 9
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/detached.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/detached.log" 'session-stopped ' 1
if rg '^frame |protocol error' "$UMBRIEL_RUNTIME_DIR/detached.log"; then exit 1; fi
"$UMBRIEL" output-create HEADLESS-2 > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/fallback-reattached.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/fallback-reattached.log" 'session-stopped ' 1
if rg '^frame |protocol.error' "$UMBRIEL_RUNTIME_DIR/fallback-reattached.log"; then exit 1; fi
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" msg workspace-switch private > /dev/null
assert_hidden
# Losing HEADLESS-2 parks public back on its home output, behind destination at protected position 2.
"$UMBRIEL" msg window-focus "$id" > /dev/null
"$UMBRIEL" msg window-move-to-workspace public > /dev/null
"$UMBRIEL" msg workspace-move-to-output HEADLESS-2 public > /dev/null
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
"$UMBRIEL" msg workspace-switch public > /dev/null
"$UMBRIEL" workspaces --json | jq -e 'any(.[]; .name == "public" and .output == "HEADLESS-1" and .index == 2)' > /dev/null
assert_visible
"$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$UMBRIEL_RUNTIME_DIR/parked-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/parked-share.log" 'frame ' 1
"$UMBRIEL" msg workspace-return-home public > /dev/null
assert_hidden
await_lines "$UMBRIEL_RUNTIME_DIR/parked-share.log" 'session-stopped ' 1
echo 'workspace privacy follows movement, reordering, reload, mapping, overview, and direct sharing'
