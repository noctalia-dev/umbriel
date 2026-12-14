#!/usr/bin/env bash
# A client that sets linux-drm-syncobj points on a commit without a buffer stays connected, and the dropped release
# point never completes a lower point on its timeline that is still pending: a cached buffer's release point, or an
# acquire point the client has not signalled, whether from a buffer, the same commit or another commit without a buffer.
# Nor does it complete an earlier buffer's acquire point through a second import of that timeline. It signals once those
# points have, even when a later buffer acquires on it. The buffers go to a synchronized subsurface whose parent does
# not commit again, so they stay cached.
set -euo pipefail

readonly CLIENT="${UMBRIEL_SYNCOBJ_CLIENT:-./build-debug/tests/syncobj-client}"

for mode in bufferless-cached bufferless-acquire bufferless-buffer-acquire bufferless-stacked bufferless-reimported bufferless-next-acquire; do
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

echo "release points from commits without a buffer held while a lower point is pending, then signalled"
