#!/usr/bin/env bash
# harness: outputs=2
# A pointer warp that an action causes is not user activity: an idle notification stays idle across
# workspace-switch --output, which warps the cursor to the other output.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_IDLE_NOTIFY_CLIENT:-./build-debug/tests/idle-notify-client}"
CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/idle-notify-client.log"
CLIENT_FIFO="$UMBRIEL_RUNTIME_DIR/idle-notify-client.fifo"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[output.HEADLESS-1]
mode = "1280x720"
position = [0, 0]
workspaces = ["LEFT"]

[output.HEADLESS-2]
mode = "1280x720"
position = [1280, 0]
workspaces = ["RIGHT"]
CFG
"$UMBRIEL" msg config-reload > /dev/null

mkfifo "$CLIENT_FIFO"
"$CLIENT" < "$CLIENT_FIFO" > "$CLIENT_LOG" 2>&1 &
exec {CLIENT_FD}> "$CLIENT_FIFO"
await_lines "$CLIENT_LOG" idled 1

"$UMBRIEL" msg workspace-switch RIGHT --output HEADLESS-2 > /dev/null
"$UMBRIEL" msg workspace-switch LEFT --output HEADLESS-1 > /dev/null
# The client roundtrips after the switches, so a resume they caused is already in its log.
echo >&"$CLIENT_FD"
await_lines "$CLIENT_LOG" synced 1
if grep -q '^resumed$' "$CLIENT_LOG"; then
  echo "workspace-switch --output resumed the idle client: $(tr '\n' '|' < "$CLIENT_LOG")"
  exit 1
fi

echo "action-initiated cursor warps leave the idle notification idle"
