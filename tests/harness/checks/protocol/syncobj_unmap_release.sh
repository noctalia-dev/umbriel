#!/usr/bin/env bash
# A client that unmaps an explicitly synchronized surface with a NULL buffer gets the release point of its last buffer
# signalled, whether it keeps the xdg role or destroys it first the way Chromium hides a window for a tab drag.
# Chromium waits for that release before it draws again, so a pending point leaves its re-shown window unmapped.
# The bufferless modes set sync points on commits without a buffer: the client stays connected and its buffer's release
# point still signals, and one from another surface on the same timeline does not release the shown buffer early.
set -euo pipefail

readonly CLIENT="${UMBRIEL_SYNCOBJ_CLIENT:-./build-debug/tests/syncobj-client}"

for mode in role-destroy unmap bufferless bufferless-shared; do
  log="$UMBRIEL_RUNTIME_DIR/syncobj-$mode.log"
  if ! "$CLIENT" "$mode" > "$log" 2>&1; then
    echo "$mode: $(cat "$log")"
    exit 1
  fi
  if ! grep -q '^released$' "$log"; then
    echo "$mode: release point not reported: $(cat "$log")"
    exit 1
  fi
done

echo "release points signalled after a NULL buffer commit, with and without the xdg role and with stray sync points"
