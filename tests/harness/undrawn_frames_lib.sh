#!/usr/bin/env bash
# Shared by the checks that measure the frame-callback rate of a window no output draws. An X11 client that presents
# back to back completes about 60 presents a second when drawn or under background_render, 10 on the keepalive, and at
# most 2 on Xwayland's own one-second fallback.

readonly X_CLIENT="${UMBRIEL_XWAYLAND_PRESENT_CLIENT:-./build-debug/tests/xwayland-present-client}"
readonly NATIVE_CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly X_LOG="$UMBRIEL_RUNTIME_DIR/xpresent.log"

wait_for_windows() {
  for _ in $(seq 80); do
    [[ $("$UMBRIEL" windows --json | jq 'length') == "$1" ]] && return 0
    sleep 0.1
  done
  echo "expected $1 windows, got: $("$UMBRIEL" windows --json)"
  exit 1
}

start_x_client() {
  if [[ ! -x $X_CLIENT || -z ${DISPLAY:-} ]]; then
    echo "the Xwayland present helper or private DISPLAY is not available"
    exit 1
  fi
  mkfifo "$UMBRIEL_RUNTIME_DIR/xpresent.fifo"
  "$X_CLIENT" xpresent 400 300 < "$UMBRIEL_RUNTIME_DIR/xpresent.fifo" > "$X_LOG" 2>&1 &
  exec {x_fd}> "$UMBRIEL_RUNTIME_DIR/xpresent.fifo"
  wait_for_windows 1
  for _ in $(seq 50); do
    grep -q '^complete ' "$X_LOG" && return 0
    sleep 0.1
  done
  echo "the X11 client never completed a present: $(< "$X_LOG")"
  exit 1
}

presents() { grep -c '^complete ' "$X_LOG" || true; }

# Sets `rate` to the presents completed in one second and fails unless it lies in [min, max].
expect_rate() {
  local label=$1 min=$2 max=$3 before
  sleep 0.3 # real time: lets a present queued before the state change complete
  before=$(presents)
  sleep 1 # real time: counts the presents Xwayland completes per wall-clock second
  rate=$(($(presents) - before))
  if ((rate < min || rate > max)); then
    echo "$label: expected $min to $max presents in 1 s, got $rate"
    exit 1
  fi
}

# Rewrites the config's background_render value and reloads.
set_background_render() {
  sed -i "s/^background_render = .*/background_render = $1/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
}
