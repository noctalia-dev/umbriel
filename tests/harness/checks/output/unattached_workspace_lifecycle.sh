#!/usr/bin/env bash
# Unmapping, remapping, closing windows, reattaching, and shutting down while a named workspace
# is detached in unattached storage (Workspace::m_group == nullptr) must not crash and must preserve
# workspace identity and focus replacement.
set -euo pipefail

# shellcheck source=tests/harness/lib.sh
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="$UMBRIEL_UNMAP_CLIENT"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
workspaces = ["code"]
EOF
"$UMBRIEL" msg config-reload > /dev/null

assert_workspace() {
  local want_id=$1 want_output=$2 want_count=$3 want_focus=$4 ws
  ws=$("$UMBRIEL" workspaces --json | jq -c --arg id "$want_id" '.[] | select(.id == $id)')
  if [[ -z $ws ]]; then
    echo "workspace '$want_id' missing: $("$UMBRIEL" workspaces --json)"
    return 1
  fi
  if ! jq -e \
    --arg output "$want_output" \
    --argjson count "$want_count" \
    --arg focus "$want_focus" '
    ((.output // "null") == $output) and
    (.window_count == $count) and
    (.focused_window == $focus)
  ' <<< "$ws" > /dev/null; then
    echo "unexpected workspace state for '$want_id' (want output=$want_output count=$want_count focus=$want_focus): $ws"
    return 1
  fi
}

# Create two tiled windows (one with stdin remap control) and one floating window on "code".
"$CLIENT" detached-keep 600 400 > "$UMBRIEL_RUNTIME_DIR/detached-keep.log" 2>&1 &
keep_pid=$!
await_window detached-keep
keep_id=$(window_by_title detached-keep | jq -r '.id')
ws_id=$(window_by_title detached-keep | jq -r '.workspace')
"$UMBRIEL" msg window-focus "$keep_id" > /dev/null

remap_fifo="$UMBRIEL_RUNTIME_DIR/remap.fifo"
mkfifo "$remap_fifo"
exec 3<> "$remap_fifo"
REMAP_ON_STDIN=1 "$CLIENT" detached-remap 600 400 <&3 > "$UMBRIEL_RUNTIME_DIR/detached-remap.log" 2>&1 &
remap_pid=$!
await_window detached-remap
remap_id=$(window_by_title detached-remap | jq -r '.id')
"$UMBRIEL" msg window-focus "$remap_id" > /dev/null

"$CLIENT" detached-float-close 600 400 > "$UMBRIEL_RUNTIME_DIR/detached-float-close.log" 2>&1 &
float_pid=$!
await_window detached-float-close
float_id=$(window_by_title detached-float-close | jq -r '.id')
"$UMBRIEL" msg window-focus "$float_id" > /dev/null
"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle

# Destroy the only output so "code" detaches into unattached storage (m_group == nullptr)
# while its windows remain attached to it.
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" settle
assert_workspace "$ws_id" null 3 "$float_id"

# 1. Close (destroy) the focused floating window while its workspace is unattached.
# Exercises focusReplacementForRemoval (floating path), setFocusedView, handleUnmap, and removeView.
kill "$float_pid"
await_window_closed detached-float-close
"$UMBRIEL" settle
assert_workspace "$ws_id" null 2 "$remap_id"

# 2. Unmap without destroying, then remap the focused tiled window while the workspace is still unattached.
# Exercises handleUnmap (setFocusedView + reconcileDynamic guard) and handleMap (restoreLaunchWorkspace + reconcileDynamic guards).
"$UMBRIEL" msg window-close "$remap_id" > /dev/null
await_window_closed detached-remap
"$UMBRIEL" settle
assert_workspace "$ws_id" null 1 "$keep_id"

printf 'r' >&3
await_window detached-remap
"$UMBRIEL" settle
if [[ $(window_by_title detached-remap | jq -r '.workspace') != "$ws_id" ]]; then
  echo "remapped window did not stay on detached workspace '$ws_id': $(window_by_title detached-remap)"
  exit 1
fi
assert_workspace "$ws_id" null 2 "$keep_id"

# 3. Destroy the remapped tiled window while the workspace is still unattached.
# Exercises focusReplacementForRemoval (tiled column path), setFocusedView, handleUnmap, and removeView.
kill "$remap_pid"
await_window_closed detached-remap
"$UMBRIEL" settle
assert_workspace "$ws_id" null 1 "$keep_id"

# 4. Bring the output back and confirm the detached workspace reattaches with its original ID and survivor. One
# declared while no output existed must offer clients the same capabilities as one created on an output.
sed -i 's/workspaces = \["code"\]/workspaces = ["code", "late"]/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" settle
assert_workspace "$ws_id" HEADLESS-1 1 "$keep_id"
capabilities=$("$UMBRIEL_WORKSPACE_CLIENT" --capabilities)
if [[ $(cut -f1 <<< "$capabilities" | sort | paste -sd,) != code,late || $(cut -f2 <<< "$capabilities" | sort -u | wc -l) -ne 1 ]]; then
  echo "workspaces do not offer the same capabilities: $capabilities"
  exit 1
fi

# 5. Detach again and close the last window (setFocusedView(nullptr)), then exit with the workspace still parked
# so compositor shutdown exercises Server::~Server() tearing down parked workspaces safely.
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" settle
kill "$keep_pid"
await_window_closed detached-keep
"$UMBRIEL" settle
assert_workspace "$ws_id" null 0 ""

echo "unattached workspace unmap, remap, close, reattach, and parked shutdown succeeded"
