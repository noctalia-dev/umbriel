#!/usr/bin/env bash
# A hidden window that draws only on frame callbacks still commits a resize sent while it is hidden.
set -euo pipefail

for i in 1 2; do
  # Constant output keeps a frame callback pending, so the resize waits for that callback.
  foot sh -c 'while :; do date +%N; sleep 0.02; done' > /dev/null 2>&1 &
  for _ in $(seq 60); do
    (($("$UMBRIEL" windows --json | jq 'length') == i)) && break
    sleep 0.1
  done
done
"$UMBRIEL" settle

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
sleep 0.5 # real time: the frame tick that served the switch runs out

printf '\n[layout]\ngap = 60\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
if ! timeout 5 "$UMBRIEL" settle; then
  echo "the hidden windows never committed their new size: $("$UMBRIEL" windows --json)"
  exit 1
fi

echo "hidden windows committed a resize without being shown"
