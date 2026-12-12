#!/usr/bin/env bash
# harness: outputs=1
# Unmapping, remapping, closing, or reconfiguring windows on a detached (unattached) named workspace
# must not crash when Workspace::m_group is null, and surviving windows must reattach cleanly when
# the output returns.
set -euo pipefail

readonly CLIENT="$UMBRIEL_UNMAP_CLIENT"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[output.HEADLESS-1]
workspaces = ["code"]
EOF
"$UMBRIEL" msg config-reload > /dev/null

field_of() {
  "$UMBRIEL" windows --json | jq -r --arg title "$1" --arg field "$2" \
    '.[] | select(.title == $title) | .[$field]'
}

wait_for_count() {
  local want=$1
  for _ in $(seq 50); do
    [[ $("$UMBRIEL" windows --json | jq 'length') == "$want" ]] && return 0
    sleep 0.1
  done
  echo "expected $want windows, got: $("$UMBRIEL" windows --json)"
  return 1
}

declare -a CLIENT_PIDS=()
cleanup_clients() {
  local pid
  for pid in "${CLIENT_PIDS[@]:-}"; do
    kill "$pid" 2>/dev/null || true
  done
}
trap cleanup_clients EXIT

spawn_client() {
  local title=$1 expected=$2 id
  "$CLIENT" "$title" 600 400 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  CLIENT_PIDS+=($!)
  wait_for_count "$expected"
  id=$(field_of "$title" id)
  if [[ -z $id ]]; then
    echo "client '$title' did not map: $(< "$UMBRIEL_RUNTIME_DIR/$title.log")"
    return 1
  fi
  "$UMBRIEL" msg window-focus "$id" > /dev/null
}

# Create two tiled windows and one floating window on the named workspace "code",
# plus a tiled window backed by a FIFO so we can unmap and remap it while detached.
spawn_client detached-keep 1

remap_fifo="$UMBRIEL_RUNTIME_DIR/remap.fifo"
mkfifo "$remap_fifo"
exec 3<> "$remap_fifo"
REMAP_ON_STDIN=1 "$CLIENT" detached-remap 600 400 <&3 > "$UMBRIEL_RUNTIME_DIR/detached-remap.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for_count 2
remap_id=$(field_of detached-remap id)
"$UMBRIEL" msg window-focus "$remap_id" > /dev/null

spawn_client detached-float-close 3
float_pid=${CLIENT_PIDS[2]}
remap_pid=${CLIENT_PIDS[1]}

"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle

# Destroy the only output so "code" detaches into unattached storage (m_group == nullptr)
# while its windows remain attached to it.
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" settle

if ! "$UMBRIEL" workspaces --json | jq -e 'any(.[]; .name == "code" and .output == null)' > /dev/null; then
  echo "workspace 'code' did not detach on last output loss: $("$UMBRIEL" workspaces --json)"
  exit 1
fi

# 1. Close (destroy) the focused floating window while its workspace is unattached.
# Exercises focusReplacementForRemoval (floating path), setFocusedView, handleUnmap, and removeView.
kill "$float_pid"
wait_for_count 2

# 2. Unmap without destroying, then remap the focused tiled window while the workspace is still unattached.
# Exercises handleUnmap (setFocusedView + reconcileDynamic guard) and handleMap (restoreLaunchWorkspace + reconcileDynamic guards).
"$UMBRIEL" msg window-close "$remap_id" > /dev/null
wait_for_count 1
printf 'r' >&3
wait_for_count 2

# 3. Destroy the remapped tiled window while the workspace is still unattached.
# Exercises focusReplacementForRemoval (tiled column path), setFocusedView, handleUnmap, and removeView.
kill "$remap_pid"
wait_for_count 1

# 4. Reload config while the workspace is still unattached.
# Exercises Workspace::applyLayoutConfig / rename with m_group == nullptr.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[workspace]]
name = "code"
home_output = "HEADLESS-1"
layout.mode = "dwindle"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

# 5. Bring the output back and confirm the detached workspace reattaches with the surviving window.
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" settle

windows=$("$UMBRIEL" windows --json)
if ! jq -e '
  length == 1 and
  .[0].title == "detached-keep" and
  .[0].output == "HEADLESS-1" and
  .[0].focused == true
' <<< "$windows" > /dev/null; then
  echo "surviving window did not reattach cleanly: $windows"
  exit 1
fi

# 6. Also verify closing the last remaining window on an unattached workspace (setFocusedView(nullptr)).
"$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
"$UMBRIEL" settle
kill "${CLIENT_PIDS[0]}"
wait_for_count 0
"$UMBRIEL" output-create HEADLESS-1 > /dev/null
"$UMBRIEL" settle

echo "unattached workspace unmap, remap, close, config reload, and output reattach succeeded"
