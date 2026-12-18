#!/usr/bin/env bash
# harness: outputs=2
# Workspace selectors follow membership, position and output changes without relying on a changed layout or focus.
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
[[window_rule]]
match.app_id = "^workspace-secret$"
match.workspace = "private"
block_capture = true
[[window_rule]]
match.title = "^born-private$"
default_workspace = "private"
[[window_rule]]
match.title = "^moving-secret$"
match.workspace = 1
match.output = "^HEADLESS-2$"
block_capture = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch public > /dev/null
APP_ID=workspace-secret FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" moving-secret 400 300 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window moving-secret
id=$(window_by_title moving-secret | jq -r .id)
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/workspace-rule.png"
assert_visible() {
  "$UMBRIEL" settle > /dev/null
  grim "$IMAGE"
  local pixels
  pixels=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r>0.9&&b>0.9&&g<0.1')
  ((pixels > 1000)) || { echo 'unprotected window missing from capture'; return 1; }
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
"$UMBRIEL" msg window-move-to-workspace public > /dev/null
assert_visible
"$UMBRIEL" msg window-move-to-workspace private > /dev/null
assert_hidden
# Another app on that same workspace remains capturable.
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" witness 300 200 > "$UMBRIEL_RUNTIME_DIR/witness.log" 2>&1 &
await_window witness
assert_hidden
green=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g>0.9&&r<0.1&&b<0.1')
((green > 1000)) || { echo 'workspace rule hid another app'; exit 1; }
"$UMBRIEL" msg window-focus "$id" > /dev/null
# Switching to a positional rule must invalidate the rule cache on reload.
sed -i 's/match.workspace = "private"/match.workspace = 2\nmatch.output = "^HEADLESS-1$"/' "$UMBRIEL_CONFIG"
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
"$UMBRIEL" msg window-toggle-pinned > /dev/null
"$UMBRIEL" msg workspace-switch public > /dev/null
assert_visible
"$UMBRIEL" msg workspace-switch private > /dev/null
assert_hidden
"$UMBRIEL" msg window-toggle-pinned > /dev/null
APP_ID=workspace-secret FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" born-private 300 200 > "$UMBRIEL_RUNTIME_DIR/born.log" 2>&1 &
await_window born-private
assert_hidden
"$UMBRIEL" msg overview-open > /dev/null
assert_hidden
echo 'workspace rules follow movement, reordering, output transfers, mapping, reload, and direct sharing'

# Modal attachments own no workspace pointer; a child-specific rule must use the parent's effective workspace.
"$UMBRIEL" msg overview-close > /dev/null
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[[window_rule]]
match.title = "^transient-child$"
match.workspace = "private"
block_capture = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
TRANSIENT_MODAL=1 TRANSIENT_SUITE=mapped-together "$UMBRIEL_UNMAP_CLIENT" transient-child 400 300 > "$UMBRIEL_RUNTIME_DIR/dialog.log" 2>&1 &
await_window transient-child
parent=$(window_by_title transient-parent | jq -r .id)
child=$(window_by_title transient-child | jq -r .id)
"$UMBRIEL_CAPTURE_CLIENT" --window "$child" > "$UMBRIEL_RUNTIME_DIR/dialog-denied.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/dialog-denied.log" 'session-stopped ' 1
if rg '^frame |protocol error' "$UMBRIEL_RUNTIME_DIR/dialog-denied.log"; then exit 1; fi
"$UMBRIEL" msg window-focus "$parent" > /dev/null
"$UMBRIEL" msg window-move-to-workspace public > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$child" > "$UMBRIEL_RUNTIME_DIR/dialog-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/dialog-share.log" 'frame ' 1
"$UMBRIEL" msg window-move-to-workspace private > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/dialog-share.log" 'session-stopped ' 1
echo 'attached dialog rules follow initial attachment and parent moves, including capture revocation'
