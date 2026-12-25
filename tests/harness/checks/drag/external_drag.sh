#!/usr/bin/env bash
# Opening the overview while a client owns a data-device drag must be refused. Otherwise the overview consumes the physical button release, leaving wlroots'
# pointer and keyboard drag grabs active indefinitely.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly LEFT_BUTTON=272
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly DRAG_CLIENT="${UMBRIEL_DRAG_CLIENT:-./build-debug/tests/drag-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/drag-client.log"

if [[ ! -x $POINTER ]]; then
  echo "pointer client not built at $POINTER"
  exit 1
fi
if [[ ! -x $DRAG_CLIENT ]]; then
  echo "drag client not built at $DRAG_CLIENT"
  exit 1
fi

overview_state() {
  python3 - "$UMBRIEL_SOCKET" <<'PY'
import json
import socket
import sys

client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
client.settimeout(2)
client.connect(sys.argv[1])
client.sendall(b'{"cmd":"subscribe","events":["overview"]}\n')
line = b""
while b"\n" not in line:
    line += client.recv(4096)
event = json.loads(line.split(b"\n", 1)[0])
print("true" if event.get("data", {}).get("open") is True else "false")
PY
}

# Ending a short drag without leaving its source surface must generate fresh pointer input. Clients use that input to restore the hover cursor which they
# replaced while dragging.
"$DRAG_CLIENT" cursor-refresh > "$CLIENT_LOG" 2>&1 &
DRAG_PID=$!
for _ in $(seq 50); do
  grep -q '^ready$' "$CLIENT_LOG" && break
  sleep 0.1
done
if ! grep -q '^ready$' "$CLIENT_LOG"; then
  echo "timed out waiting for cursor refresh drag surface"
  exit 1
fi

"$POINTER" "$OUTPUT_W" "$OUTPUT_H" \
  move 32 32 press "$LEFT_BUTTON" move 48 48 pause 100 release "$LEFT_BUTTON"
for _ in $(seq 50); do
  grep -q '^pointer-refreshed$' "$CLIENT_LOG" && break
  sleep 0.1
done
if ! grep -q '^pointer-refreshed$' "$CLIENT_LOG"; then
  echo "pointer input was not refreshed after the drag ended"
  cat "$CLIENT_LOG"
  exit 1
fi
wait "$DRAG_PID"

: > "$CLIENT_LOG"

"$DRAG_CLIENT" > "$CLIENT_LOG" 2>&1 &
DRAG_PID=$!
for _ in $(seq 50); do
  grep -q '^ready$' "$CLIENT_LOG" && break
  kill -0 "$DRAG_PID" 2>/dev/null || {
    echo "drag client exited before mapping"
    cat "$CLIENT_LOG"
    exit 1
  }
  sleep 0.1
done
if ! grep -q '^ready$' "$CLIENT_LOG"; then
  echo "timed out waiting for drag surface"
  exit 1
fi

# Press on the small top-left layer surface, move away from its passthrough
# region, hold long enough to request the overview, then physically release.
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" \
  move 32 32 press "$LEFT_BUTTON" move 640 360 pause 2000 release "$LEFT_BUTTON" &
POINTER_PID=$!
for _ in $(seq 50); do
  grep -q '^drag-started$' "$CLIENT_LOG" && break
  sleep 0.1
done
if ! grep -q '^drag-started$' "$CLIENT_LOG"; then
  echo "timed out waiting for data-device drag"
  cat "$CLIENT_LOG"
  exit 1
fi

"$UMBRIEL" msg overview-open > /dev/null
sleep 0.3 # real time: proves the overview stays closed
if [[ $(overview_state) != false ]]; then
  echo "overview opened while a client drag was active"
  exit 1
fi

wait "$POINTER_PID"
for _ in $(seq 50); do
  grep -q '^drag-cancelled$' "$CLIENT_LOG" && break
  sleep 0.1
done
if ! grep -q '^drag-cancelled$' "$CLIENT_LOG"; then
  echo "physical release did not finish the client drag"
  cat "$CLIENT_LOG"
  exit 1
fi
wait "$DRAG_PID"

# The refused request must not poison later overview activation.
"$UMBRIEL" msg overview-open > /dev/null
for _ in $(seq 20); do
  [[ $(overview_state) == true ]] && break
  sleep 0.1
done
if [[ $(overview_state) != true ]]; then
  echo "overview did not open after the client drag ended"
  exit 1
fi

# Panels remain interactive above the overview and can initiate their own
# client drag. Its release still belongs to the data-device grab, not a card.
for action in release escape; do
  log="$UMBRIEL_RUNTIME_DIR/panel-$action.log"
  "$DRAG_CLIENT" > "$log" 2>&1 &
  DRAG_PID=$!
  await_lines "$log" 'ready$' 1
  "$UMBRIEL" settle > /dev/null
  pointer_hold "$OUTPUT_W" "$OUTPUT_H" move 32 32 press "$LEFT_BUTTON" -- move 640 360 mark center hold release "$LEFT_BUTTON"
  await_lines "$log" 'drag-started$' 1
  pointer_step center
  if [[ $action == escape ]]; then
    "$POINTER" "$OUTPUT_W" "$OUTPUT_H" keyboard-only tap 1
    await_lines "$log" 'drag-cancelled$' 1
  fi
  pointer_release
  await_lines "$log" 'drag-cancelled$' 1
  wait "$DRAG_PID"
  [[ $(overview_state) == true ]]
done

# If the overview swallowed the release after Escape, the seat still has a button down and the picker stays queued.
capture_log="$UMBRIEL_RUNTIME_DIR/panel-capture.log"
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null && echo captured > '$capture_log'" > /dev/null
"$POINTER" "$OUTPUT_W" "$OUTPUT_H" move 120 90 press "$LEFT_BUTTON" move 400 270 release "$LEFT_BUTTON" tap 28
await_lines "$capture_log" 'captured$' 1

echo "client drags keep seat ownership across overview activation"
