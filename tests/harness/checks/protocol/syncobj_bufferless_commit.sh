#!/usr/bin/env bash
# A client that sets linux-drm-syncobj points on a commit without a buffer stays connected, and its next buffer takes
# the ones it lacks. An unused release point is never signalled, so it cannot complete a cached buffer's release point
# or a pending acquire point, through the same import or a second one. The buffers for those cases go to a synchronized
# subsurface whose parent does not commit again, so they stay cached.
set -euo pipefail

readonly CLIENT="${UMBRIEL_SYNCOBJ_CLIENT:-./build-debug/tests/syncobj-client}"

for mode in bufferless-cached bufferless-acquire bufferless-reimported \
  bufferless-carried bufferless-split bufferless-replaced; do
  log="$UMBRIEL_RUNTIME_DIR/syncobj-$mode.log"
  if ! "$CLIENT" "$mode" > "$log" 2>&1; then
    echo "$mode: $(cat "$log")"
    exit 1
  fi
  if ! grep -q '^ok$' "$log"; then
    echo "$mode: expectations not reported: $(cat "$log")"
    exit 1
  fi
done

echo "points from commits without a buffer went to the next buffer that lacked them, and never signalled otherwise"
