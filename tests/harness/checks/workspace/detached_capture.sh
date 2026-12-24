#!/usr/bin/env bash
# harness: outputs=2
# Privacy follows an unnamed workspace through a refuge, loss of all outputs, and restoration.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
readonly BASELINE="$(< "$UMBRIEL_CONFIG")"
# Closing the last parked window prunes its refuge and moves the next workspace into a private position.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-2]
workspaces = "dynamic"
[[workspace]]
index = 2
output = "HEADLESS-2"
block_capture = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-2 > /dev/null
"$UMBRIEL_UNMAP_CLIENT" anchor 400 300 > "$UMBRIEL_RUNTIME_DIR/anchor.log" 2>&1 &
await_window anchor
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-1 > /dev/null
"$UMBRIEL_UNMAP_CLIENT" parked 400 300 > "$UMBRIEL_RUNTIME_DIR/parked.log" 2>&1 &
parked_pid=$!
await_window parked
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" msg workspace-switch --index 3 --output HEADLESS-2 > /dev/null
FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" survivor 400 300 > "$UMBRIEL_RUNTIME_DIR/survivor.log" 2>&1 &
await_window survivor
survivor=$(window_by_title survivor | jq -r .id)
"$UMBRIEL_CAPTURE_CLIENT" --window "$survivor" > "$UMBRIEL_RUNTIME_DIR/survivor-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/survivor-share.log" 'frame ' 1
kill "$parked_pid"
await_window_closed parked
await_lines "$UMBRIEL_RUNTIME_DIR/survivor-share.log" 'session-stopped ' 1
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$UMBRIEL_RUNTIME_DIR/renumbered.png"
"$UMBRIEL" msg window-close "$survivor" > /dev/null
"$UMBRIEL" msg window-close "$(window_by_title anchor | jq -r .id)" > /dev/null
await_window_closed survivor
await_window_closed anchor
"$UMBRIEL" output-create HEADLESS-1 > /dev/null

printf '%s\n' "$BASELINE" > "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-1]
workspaces = 2
[output.HEADLESS-2]
workspaces = 2
[[workspace]]
index = 2
output = "HEADLESS-1"
block_capture = true
[[window_rule]]
match.title = "^private-float$"
default_floating = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-1 > /dev/null
"$UMBRIEL_UNMAP_CLIENT" public 400 300 > "$UMBRIEL_RUNTIME_DIR/public.log" 2>&1 &
await_window public
public=$(window_by_title public | jq -r .id)
"$UMBRIEL" msg workspace-switch --index 2 --output HEADLESS-1 > /dev/null
FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" private-tile 400 300 > "$UMBRIEL_RUNTIME_DIR/tile.log" 2>&1 &
await_window private-tile
tile=$(window_by_title private-tile | jq -r .id)
FILL_COLOR=0xFFFF00FF "$UMBRIEL_UNMAP_CLIENT" private-float 400 300 > "$UMBRIEL_RUNTIME_DIR/float.log" 2>&1 &
await_window private-float
floating=$(window_by_title private-float | jq -r .id)
deny_capture() {
  local id=$1 log="$UMBRIEL_RUNTIME_DIR/$2.log"
  "$UMBRIEL_CAPTURE_CLIENT" --window "$id" > "$log" 2>&1 &
  await_lines "$log" 'session-stopped ' 1
  if rg '^frame |protocol error' "$log"; then return 1; fi
}
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$UMBRIEL_RUNTIME_DIR/before.png"
deny_capture "$tile" before-tile
deny_capture "$floating" before-float
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
# With another output available, the windows live in a refuge with a different position and output.
deny_capture "$tile" refuge-tile
deny_capture "$floating" refuge-float
"$UMBRIEL" msg window-focus "$tile" > /dev/null
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$UMBRIEL_RUNTIME_DIR/refuge.png"
# Unprotected windows remain available for direct sharing on the surviving output.
"$UMBRIEL_CAPTURE_CLIENT" --window "$public" > "$UMBRIEL_RUNTIME_DIR/public-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/public-share.log" 'frame ' 1
# Re-resolve the saved output and workspace position on a workspace-policy reload.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
gap = 9
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
deny_capture "$tile" reloaded-tile
deny_capture "$floating" reloaded-float
sed -i 's/block_capture = true/block_capture = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$tile" > "$UMBRIEL_RUNTIME_DIR/reload-tile-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/reload-tile-share.log" 'frame ' 1
"$UMBRIEL_CAPTURE_CLIENT" --window "$floating" > "$UMBRIEL_RUNTIME_DIR/reload-float-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/reload-float-share.log" 'frame ' 1
sed -i 's/block_capture = false/block_capture = true/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/reload-tile-share.log" 'session-stopped ' 1
await_lines "$UMBRIEL_RUNTIME_DIR/reload-float-share.log" 'session-stopped ' 1
# Leaving the refuge deliberately releases its policy; joining it again restores protection.
refuge=$(window_by_title private-tile | jq -r .workspace)
refuge_index=$("$UMBRIEL" workspaces --json | jq -r --arg id "$refuge" '.[] | select(.id == $id) | .index')
"$UMBRIEL" msg window-focus "$floating" > /dev/null
"$UMBRIEL" msg window-move-to-workspace --index 1 --output HEADLESS-2 > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$floating" > "$UMBRIEL_RUNTIME_DIR/refuge-moved-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/refuge-moved-share.log" 'frame ' 1
"$UMBRIEL" msg window-move-to-workspace --index "$refuge_index" > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/refuge-moved-share.log" 'session-stopped ' 1
"$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
deny_capture "$tile" detached-tile
deny_capture "$floating" detached-float
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" msg workspace-switch --index 2 --output HEADLESS-1 > /dev/null
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$UMBRIEL_RUNTIME_DIR/reattached.png"
deny_capture "$tile" restored-tile
# An intentional move to a public workspace clears the restriction; it must not become sticky.
"$UMBRIEL" msg window-focus "$floating" > /dev/null
"$UMBRIEL" msg window-move-to-workspace --index 1 > /dev/null
"$UMBRIEL_CAPTURE_CLIENT" --window "$floating" > "$UMBRIEL_RUNTIME_DIR/moved-share.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/moved-share.log" 'frame ' 1
"$UMBRIEL" msg window-move-to-workspace --index 2 > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/moved-share.log" 'session-stopped ' 1
# At capacity there is no separate refuge. Merged windows retain protection from their saved origin.
sed -i '/^\[output.HEADLESS-2\]$/,+1s/workspaces = 2/workspaces = 64/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" output-create HEADLESS-2 > /dev/null
"$UMBRIEL" workspaces --json | jq -e '[.[] | select(.output == "HEADLESS-2")] | length == 64' > /dev/null
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
deny_capture "$tile" merged-tile
deny_capture "$floating" merged-float
echo 'unnamed workspace privacy survives output loss and reload, and follows restored windows and deliberate moves'
