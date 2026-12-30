#!/usr/bin/env bash
# harness: outputs=2
# harness: overrides=true
# A head whose backend refuses the configured state keeps its own, while a reload still applies the others
set -euo pipefail

fail() {
  echo "$1"
  exit 1
}

state() {
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL" outputs --json | jq -rS --arg name "$1" \
    '.[] | select(.name == $name) | "\(.enabled) \(.logical_size.width)x\(.logical_size.height) \(.scale + 0)"'
}

effective() {
  "$UMBRIEL" config dump --json | jq -r --arg name "$1" --arg key "$2" '.effective.output[$name][$key]'
}

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[output.HEADLESS-2]
mode = "800x600"

[output.HEADLESS-1]
mode = "1024x768"
CONFIG

"$UMBRIEL" output-commit-fail HEADLESS-2 1 > /dev/null
"$UMBRIEL" msg config-reload > /dev/null || fail "a refused head failed the reload of a valid config"

[[ $(state HEADLESS-2) == "true 1280x720 1" ]] || fail "the refused head changed: $(state HEADLESS-2)"
[[ $(state HEADLESS-1) == "true 1024x768 1" ]] || fail "the other head was held back: $(state HEADLESS-1)"
[[ $(effective HEADLESS-2 mode) == 800x600 ]] || fail "the config lost what was asked: $(effective HEADLESS-2 mode)"
grep -q "output 'HEADLESS-2': failed to commit configured state" "$UMBRIEL_LOG" || fail "the refusal was not logged"

# A preview is refused as a whole instead, and gives the head that took it its state back.
"$UMBRIEL" output-commit-fail HEADLESS-2 1 > /dev/null
python3 - <<'PY' || fail "a preview with a refused head was not refused"
import json
import os
import socket

with socket.socket(socket.AF_UNIX) as client:
    client.connect(os.environ["UMBRIEL_SOCKET"])
    changes = {f"output.HEADLESS-{head}.scale": 2 for head in (1, 2)}
    client.sendall((json.dumps({"cmd": "output-preview", "set": changes}) + "\n").encode())
    reply = json.loads(client.makefile("rb").readline())
print(reply)
raise SystemExit(reply.get("err") != "failed to apply the output preview")
PY
[[ $(state HEADLESS-2) == "true 1280x720 1" ]] || fail "the refused preview changed HEADLESS-2: $(state HEADLESS-2)"
[[ $(state HEADLESS-1) == "true 1024x768 1" ]] || fail "the refused preview stayed on HEADLESS-1: $(state HEADLESS-1)"

# The next output change tries the refused head again.
"$UMBRIEL" config set output.HEADLESS-1.scale 2 > /dev/null
[[ $(state HEADLESS-2) == "true 800x600 1" ]] || fail "the head never took its config: $(state HEADLESS-2)"
[[ $(state HEADLESS-1) == "true 512x384 2" ]] || fail "HEADLESS-1 did not take its scale: $(state HEADLESS-1)"

echo "a refused head kept its state, the others followed the config, and the next change retried it"
