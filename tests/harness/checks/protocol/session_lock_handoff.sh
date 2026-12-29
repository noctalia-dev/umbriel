#!/usr/bin/env bash
# harness: outputs=2
# A lock request keeps the current desktop visible until every active output has a mapped lock surface. Once the
# surfaces are ready, the compositor switches both outputs to secure content and confirms the lock only after those
# frames are presented. A client that never commits still completes through the opaque compositor blank after the
# bounded surface deadline.
set -euo pipefail

readonly LAYER_CLIENT="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LOCK_CLIENT="${UMBRIEL_LOCK_CLIENT:-./build-debug/tests/lock-client}"
readonly PROBE="${UMBRIEL_PIXEL_PROBE:-./build-debug/tests/pixel-probe}"

wait_for_line() {
  local file=$1 line=$2 attempts=${3:-100}
  for _ in $(seq "$attempts"); do
    grep -qx "$line" "$file" 2>/dev/null && return 0
    sleep 0.05
  done
  echo "never saw '$line' in $file: $(cat "$file" 2>/dev/null || true)"
  return 1
}

assert_pixel() {
  local image=$1 expected_r=$2 expected_g=$3 expected_b=$4 description=$5
  local r g b
  read -r r g b < <("$PROBE" "$image" pixel 32 32)
  if ((r < expected_r - 2 || r > expected_r + 2
      || g < expected_g - 2 || g > expected_g + 2
      || b < expected_b - 2 || b > expected_b + 2)); then
    echo "$description: expected $expected_r $expected_g $expected_b, got $r $g $b"
    return 1
  fi
}

capture_native() {
  local image=$1
  shift
  "$UMBRIEL" msg "$@" --pipe "cat > '$image.part' && mv '$image.part' '$image'" > /dev/null
  for _ in {1..200}; do
    [[ -s $image ]] && return 0
    sleep 0.02
  done
  echo "no image from $*"
  return 1
}

expect_rejected() {
  if "$UMBRIEL" msg "$@" --pipe "cat > /dev/null" > /dev/null 2>&1; then
    echo "unexpected capture during session lock: $*"
    exit 1
  fi
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#00000000"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for output in HEADLESS-1 HEADLESS-2; do
  log="$UMBRIEL_RUNTIME_DIR/background-$output.log"
  "$LAYER_CLIENT" "$output" 0 > "$log" 2>&1 &
  wait_for_line "$log" ready
done

first_log="$UMBRIEL_RUNTIME_DIR/lock-ready.log"
first_fifo="$UMBRIEL_RUNTIME_DIR/lock-ready-control"
mkfifo "$first_fifo"
exec {first_fd}<> "$first_fifo"
"$LOCK_CLIENT" --defer-commit <&"$first_fd" > "$first_log" 2>&1 &
first_pid=$!
wait_for_line "$first_log" configured
echo commit-first >&"$first_fd"
wait_for_line "$first_log" committed-first
"$UMBRIEL" lock --json | jq -e '. == {id:1, state:"pending", logind:"none"}' > /dev/null
if grep -q '^locked$' "$first_log"; then
  echo "the compositor confirmed the lock before the client committed its surfaces"
  exit 1
fi

for output in HEADLESS-1 HEADLESS-2; do
  image="$UMBRIEL_RUNTIME_DIR/pending-$output.png"
  grim -o "$output" "$image"
  assert_pixel "$image" 85 119 170 "pending lock hid the desktop on $output"
done

# The previous desktop is still on screen during handoff.
expect_rejected screenshot-output
echo commit >&"$first_fd"
wait_for_line "$first_log" locked
"$UMBRIEL" lock --json | jq -e '. == {id:1, state:"locked", logind:"none"}' > /dev/null
for output in HEADLESS-1 HEADLESS-2; do
  image="$UMBRIEL_RUNTIME_DIR/ready-$output.png"
  grim -o "$output" "$image"
  assert_pixel "$image" 16 32 48 "ready lock surface was not presented on $output"
done

expect_rejected screenshot-window
expect_rejected screenshot-region
capture_native "$UMBRIEL_RUNTIME_DIR/locked.png" screenshot-output HEADLESS-2
assert_pixel "$UMBRIEL_RUNTIME_DIR/locked.png" 16 32 48 "native output missed the lock surface"
capture_native "$UMBRIEL_RUNTIME_DIR/locked-all.png" screenshot-all
assert_pixel "$UMBRIEL_RUNTIME_DIR/locked-all.png" 16 32 48 "native desktop missed the lock surface"

handler_log="$UMBRIEL_RUNTIME_DIR/handler.log"
"$UMBRIEL_SCREENSHOT_CLIENT" handler > "$handler_log" 2>&1 &
handler_pid=$!
wait_for_line "$handler_log" handling
"$UMBRIEL" msg screenshot-output > /dev/null
wait_for_line "$handler_log" 'started 1 0 1'
kill "$handler_pid"
wait "$handler_pid" 2> /dev/null || true

echo unlock >&"$first_fd"
wait_for_line "$first_log" unlocked
wait "$first_pid"
exec {first_fd}>&-
capture_native "$UMBRIEL_RUNTIME_DIR/restored.png" screenshot-output HEADLESS-1
assert_pixel "$UMBRIEL_RUNTIME_DIR/restored.png" 85 119 170 "native capture did not resume after unlock"

timeout_log="$UMBRIEL_RUNTIME_DIR/lock-timeout.log"
timeout_fifo="$UMBRIEL_RUNTIME_DIR/lock-timeout-control"
mkfifo "$timeout_fifo"
exec {timeout_fd}<> "$timeout_fifo"
"$LOCK_CLIENT" --defer-commit <&"$timeout_fd" > "$timeout_log" 2>&1 &
timeout_pid=$!
wait_for_line "$timeout_log" configured

sleep 2.5 # real time: the three-second lock surface deadline must not fire early
if grep -q '^locked$' "$timeout_log"; then
  echo "the stalled lock client bypassed the surface deadline"
  exit 1
fi
wait_for_line "$timeout_log" locked 200
"$UMBRIEL" lock --json | jq -e '. == {id:2, state:"locked", logind:"none"}' > /dev/null

for output in HEADLESS-1 HEADLESS-2; do
  image="$UMBRIEL_RUNTIME_DIR/timeout-$output.png"
  grim -o "$output" "$image"
  assert_pixel "$image" 0 0 0 "secure timeout blank was not opaque on $output"
done

capture_native "$UMBRIEL_RUNTIME_DIR/blank.png" screenshot-output HEADLESS-1
assert_pixel "$UMBRIEL_RUNTIME_DIR/blank.png" 0 0 0 "native capture missed the opaque lock blank"

echo unlock >&"$timeout_fd"
wait_for_line "$timeout_log" unlocked
wait "$timeout_pid"
exec {timeout_fd}>&-

echo "session lock handoff kept both outputs seamless and retained the secure timeout fallback"
