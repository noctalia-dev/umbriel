#!/usr/bin/env bash
# harness: overrides=true
# An output preview nobody confirms reverts by itself, and a confirmation that arrives too late reverts it as well.
# Neither writes the configuration.
set -euo pipefail

scale() { "$UMBRIEL" outputs --json | jq -c '.[0].scale'; }

request() {
  python3 - "$1" <<'PY'
import os
import socket
import sys

with socket.socket(socket.AF_UNIX) as client:
    client.settimeout(5)
    client.connect(os.environ["UMBRIEL_SOCKET"])
    client.sendall((sys.argv[1] + "\n").encode())
    print(client.makefile("rb").readline().decode())
PY
}

preview() {
  local reply
  reply=$(request '{"cmd": "output-preview", "set": {"output.HEADLESS-1.scale": 2}}')
  jq -e '.ok.id' <<< "$reply" || {
    echo "the preview did not start: $reply" >&2
    return 1
  }
}

expect_reverted() {
  if [[ $(scale) != "$before" ]]; then
    echo "$1: the output kept the previewed scale $(scale)"
    exit 1
  fi
  if [[ -e $saved ]]; then
    echo "$1: the preview reached the configuration: $(< "$saved")"
    exit 1
  fi
}

before=$(scale)
saved=$(request '{"cmd": "config-dump"}' | jq -r '.ok.overrides_path')

"$UMBRIEL" output-preview-timeout 200 > /dev/null
id=$(preview)
for _ in $(seq 100); do
  [[ $(scale) == "$before" ]] && break
  sleep 0.05
done
expect_reverted "an unconfirmed preview"
reply=$(request "{\"cmd\": \"output-confirm\", \"id\": $id}")
if ! jq -e '.err == "unknown output preview"' <<< "$reply" > /dev/null; then
  echo "an expired preview could still be confirmed: $reply"
  exit 1
fi
expect_reverted "a confirmation after the revert"

# The deadline has passed but the timer has not fired, as when both are due in one event loop turn.
"$UMBRIEL" output-preview-timeout 0 > /dev/null
id=$(preview)
if [[ $(scale) == "$before" ]]; then
  echo "the preview was not shown"
  exit 1
fi
reply=$(request "{\"cmd\": \"output-confirm\", \"id\": $id}")
if ! jq -e '.err == "output preview expired"' <<< "$reply" > /dev/null; then
  echo "a confirmation past the deadline was accepted: $reply"
  exit 1
fi
expect_reverted "a confirmation past the deadline"

echo "unconfirmed and late-confirmed previews revert without touching the configuration"
