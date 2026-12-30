#!/usr/bin/env bash
# harness: outputs=2
# A returning output brings its windows home from an idle callback. Quitting before that callback runs must still end
# cleanly, and a compositor that gives up during startup destroys the callback it never got to run.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

printf '\n[[window_rule]]\nmatch.title = "^displaced$"\ndefault_output = "HEADLESS-2"\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_UNMAP_CLIENT" displaced 400 300 > "$UMBRIEL_RUNTIME_DIR/displaced.log" 2>&1 &
await_window displaced
"$UMBRIEL" settle > /dev/null
[[ $(window_by_title displaced | jq -r .output) == HEADLESS-2 ]]

# A subscribed connection answers every request it has buffered in one event loop dispatch, so no idle runs between
# these. The listing before the quit shows the output back with its window still displaced.
python3 - "$UMBRIEL_SOCKET" <<'PY'
import json
import socket
import sys

requests = [
    {"cmd": "subscribe", "events": ["submap"]},
    {"cmd": "output-destroy", "args": ["HEADLESS-2"]},
    {"cmd": "output-create", "args": ["HEADLESS-2"]},
    {"cmd": "outputs"},
    {"cmd": "windows"},
    {"cmd": "action", "action": "session-quit", "skip_confirmation": True},
]
client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
client.settimeout(10)
client.connect(sys.argv[1])
client.sendall("".join(json.dumps(request) + "\n" for request in requests).encode())
received = b""
while chunk := client.recv(65536):
    received += chunk
replies = [reply for line in received.splitlines() if "event" not in (reply := json.loads(line))]
listings = [reply["ok"] for reply in replies if isinstance(reply.get("ok"), list)]
if any("err" in reply for reply in replies) or len(listings) != 2:
    sys.exit(f"unexpected replies: {replies}")
outputs, windows = listings
if "HEADLESS-2" not in [output["name"] for output in outputs]:
    sys.exit(f"the output was not back before the quit: {outputs}")
if [window["output"] for window in windows] != ["HEADLESS-1"]:
    sys.exit(f"the restore was not pending at the quit: {windows}")
PY
# The loop drains its idles before it ends, so the restore still ran, on a compositor that was already stopping.
grep -q 'restored 1 displaced windows' "$UMBRIEL_LOG" || { echo "the queued restore never ran"; exit 1; }

# A login host without its greeter gives up after the outputs arrived and before the loop ever runs. LeakSanitizer sees a
# callback the teardown forgot.
readonly login=$UMBRIEL_RUNTIME_DIR/login
mkdir -m 700 "$login"
status=0
env -u UMBRIEL_SOCKET -u WAYLAND_DISPLAY XDG_RUNTIME_DIR="$login" POLLEN_LOGIN_SOCKET="$login/socket" \
  WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 \
  ASAN_OPTIONS="${ASAN_OPTIONS:-}:detect_leaks=1:abort_on_error=0" \
  timeout 20 "$UMBRIEL" --greeter "$login/missing" > "$login/compositor.log" 2>&1 || status=$?
if ((status == 0 || status >= 124)) || ! grep -q 'workspace group for HEADLESS-1' "$login/compositor.log"; then
  echo "startup did not end at the missing greeter (status $status): $(tail -n 5 "$login/compositor.log")"
  exit 1
fi
if grep -qE 'WorkspaceDisplacement::scheduleRestore|ERROR: AddressSanitizer' "$login/compositor.log"; then
  echo "teardown left the queued restore behind:"
  grep -B 4 -A 8 -m 1 -E 'scheduleRestore|ERROR: AddressSanitizer' "$login/compositor.log"
  exit 1
fi
echo "a queued restore ended with the compositor, both after a quit and after a failed start"
